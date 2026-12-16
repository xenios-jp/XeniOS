/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/launcher/ios_system_link_view_controller.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "xenia/app/game_title_db.h"
#include "xenia/base/cvar.h"
#import "xenia/ui/ios/app/ios_landscape_navigation_controller.h"
#import "xenia/ui/ios/launcher/ios_compat_data.h"
#import "xenia/ui/ios/launcher/ios_game_art.h"
#import "xenia/ui/ios/shared/ios_online_features.h"
#import "xenia/ui/ios/shared/ios_system_link.h"
#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"
#import "xenia/ui/ios/shared/ios_view_helpers.h"

DECLARE_string(systemlink_transport);

namespace {

enum class Row { kTurnOnOnline, kLobby, kPrivate, kCreate, kJoin, kShare, kOnline, kNobodyOnline };

// Games listed under Playing Online Now, at most.
constexpr size_t kMaxOnlineGames = 20;

NSString* PlayersText(NSInteger players) {
  return players == 1
             ? NSLocalizedString(@"1 player",
                                 @"system link view controller: players in a game's public lobby")
             : [NSString localizedStringWithFormat:NSLocalizedString(
                                                       @"%ld players",
                                                       @"system link view controller: players "
                                                       @"in a game's public lobby"),
                                                   long(players)];
}

// Online Features is one switch for everything XeniOS sends, so turning it on from here asks
// first and says what else it starts.
}  // namespace

void xe_ios_confirm_turn_on_online_features(UIViewController* presenter, void (^turn_on)(void)) {
  xe_ios_confirm_turn_on_system_link(presenter, nil, turn_on);
}

void xe_ios_confirm_turn_on_system_link(UIViewController* presenter, NSString* reason,
                                        void (^turn_on)(void)) {
  NSString* message =
      NSLocalizedString(@"This turns on all Online Features, not only System Link: update checks, "
                        @"compatibility data, cover art, compatibility discussions and reports, "
                        @"and System Link over the internet, where players can see your IP "
                        @"address and a profile ID.",
                        @"system link view controller: alert message");
  // Only a yes to Share Diagnostics sends those; this never turns it on.
  if (xe_ios_diagnostics_available()) {
    message = [message
        stringByAppendingFormat:@" %@",
                                xe_ios_share_diagnostics_enabled()
                                    ? NSLocalizedString(@"You turned on Share Diagnostics, so "
                                                        @"crash reports and performance "
                                                        @"statistics are sent too.",
                                                        @"system link view controller: alert "
                                                        @"message")
                                    : NSLocalizedString(@"Crash reports and performance "
                                                        @"statistics are not sent: that is "
                                                        @"Share Diagnostics, which stays off.",
                                                        @"system link view controller: alert "
                                                        @"message")];
  }
  message = [message
      stringByAppendingFormat:@"\n\n%@", NSLocalizedString(@"You can change this in Settings > "
                                                            @"Privacy.",
                                                            @"system link view controller: alert "
                                                            @"message")];
  if (reason.length) {
    message = [NSString stringWithFormat:@"%@\n\n%@", reason, message];
  }
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:reason.length
                                   ? NSLocalizedString(@"Turn On System Link?",
                                                       @"system link view controller: alert title")
                                   : NSLocalizedString(@"Turn On Online Features?",
                                                       @"system link view controller: alert title")
                       message:message
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Cancel",
                                                         @"system link view controller: button")
                                 style:UIAlertActionStyleCancel
                               handler:nil]];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Turn On",
                                                         @"system link view controller: button")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 turn_on();
                               }]];
  [presenter presentViewController:alert animated:YES completion:nil];
}

namespace {

// Game names by title ID in hex, from the compatibility data.
NSDictionary<NSString*, NSString*>* LoadGameNames() {
  NSMutableDictionary<NSString*, NSString*>* names = [NSMutableDictionary dictionary];
  NSDictionary* compat = xe_load_cached_compat_data();
  for (id key in compat) {
    NSString* name = xe_string_from_object(xe_dictionary_from_object(compat[key])[@"title"]);
    if ([key isKindOfClass:[NSString class]] && name.length) {
      names[[key uppercaseString]] = name;
    }
  }
  return names;
}

// A game the compatibility data doesn't list: the bundled title database, then its title ID.
NSString* UnnamedGame(uint32_t title_id) {
  if (const xe::app::GameTitleInfo* info = xe::app::GetGameTitleInfo(title_id)) {
    if (NSString* name = [NSString stringWithUTF8String:info->name.c_str()]; name.length) {
      return name;
    }
  }
  return [NSString
      stringWithFormat:NSLocalizedString(@"Game %@", @"system link view controller: a game with "
                                                     @"no name; %@ is its title ID"),
                       XEFormatTitleIDHexUpper(title_id)];
}

// Busiest first, then by title ID.
// Each title someone plays or has players in its public lobby, by the larger count: a game in a
// Live session or a private room is played online without being in its public lobby, and the
// library's tiles already count it as played.
std::vector<std::pair<uint32_t, NSInteger>> SortedOnline() {
  NSMutableDictionary<NSNumber*, NSNumber*>* merged = [NSMutableDictionary dictionary];
  for (NSDictionary<NSNumber*, NSNumber*>* counts in
       @[ xe_ios_system_link_online_titles() ?: @{}, xe_ios_system_link_online_playing() ?: @{} ]) {
    for (NSNumber* title_id in counts) {
      merged[title_id] = @(std::max(merged[title_id].integerValue, counts[title_id].integerValue));
    }
  }
  std::vector<std::pair<uint32_t, NSInteger>> online;
  for (NSNumber* title_id in merged) {
    online.emplace_back(title_id.unsignedIntValue, merged[title_id].integerValue);
  }
  std::sort(online.begin(), online.end(), [](const auto& a, const auto& b) {
    return a.second != b.second ? a.second > b.second : a.first < b.first;
  });
  return online;
}

}  // namespace

@implementation XeniaIOSSystemLinkViewController {
  NSString* game_title_;
  uint32_t title_id_;
  void (^play_handler_)(void);
  std::vector<std::vector<Row>> sections_;
  // Title ID and players for each kOnline row, busiest first.
  std::vector<std::pair<uint32_t, NSInteger>> online_;
  // Game names by title ID in hex, from the compatibility data.
  NSDictionary<NSString*, NSString*>* names_;
}

@synthesize playHandler = play_handler_;

- (instancetype)initWithGameTitle:(NSString*)gameTitle titleID:(uint32_t)titleID {
  self = [super initWithStyle:UITableViewStyleInsetGrouped];
  if (self) {
    game_title_ = [gameTitle copy];
    title_id_ = titleID;
    self.title = NSLocalizedString(@"System Link", @"system link view controller: title");
  }
  return self;
}

- (void)dealloc {
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [names_ release];
  [game_title_ release];
  [play_handler_ release];
  [super dealloc];
}

- (void)viewDidLoad {
  [super viewDidLoad];
  if (game_title_.length) {
    self.navigationItem.subtitle = game_title_;
  }
  self.tableView.backgroundColor = [UIColor systemBackgroundColor];
  XESetSheetClose(self, self, @selector(doneTapped:));
  if (play_handler_) {
    XESetSheetActions(self, @[ [[[UIBarButtonItem alloc]
                                initWithTitle:NSLocalizedString(@"Play",
                                                                @"system link view controller: button")
                                        style:UIBarButtonItemStyleProminent
                                       target:self
                                       action:@selector(playTapped:)] autorelease] ]);
  }
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(onlineChanged:)
                                               name:XeniaIOSSystemLinkOnlineDidChangeNotification
                                             object:nil];
  [self reloadRows];
  xe_ios_system_link_refresh_online();
}

- (void)onlineChanged:(NSNotification* __unused)note {
  [self reloadRows];
}

// The name of a game someone else is playing.
- (NSString*)nameForTitleID:(uint32_t)title_id {
  if (title_id == title_id_ && game_title_.length) {
    return game_title_;
  }
  if (!names_) {
    names_ = [LoadGameNames() copy];
  }
  return names_[XEFormatTitleIDHexUpper(title_id)] ?: UnnamedGame(title_id);
}

// How many players are in this game's public lobby, or nil while that isn't known.
- (NSString*)lobbyPlayersText {
  return xe_ios_system_link_lobby_players_text(title_id_);
}

- (void)reloadRows {
  sections_.clear();
  if (!xe_ios_online_features_enabled()) {
    sections_.push_back({Row::kTurnOnOnline});
  }
  const BOOL has_room = xe_ios_system_link_room(title_id_) != nil;
  sections_.push_back(has_room ? std::vector<Row>{Row::kLobby, Row::kPrivate}
                               : std::vector<Row>{Row::kLobby});
  sections_.push_back(has_room ? std::vector<Row>{Row::kCreate, Row::kJoin, Row::kShare}
                               : std::vector<Row>{Row::kCreate, Row::kJoin});
  online_.clear();
  if (xe_ios_system_link_online_titles()) {
    online_ = SortedOnline();
    if (online_.size() > kMaxOnlineGames) {
      online_.resize(kMaxOnlineGames);
    }
    sections_.push_back(online_.empty() ? std::vector<Row>{Row::kNobodyOnline}
                                        : std::vector<Row>(online_.size(), Row::kOnline));
  }
  [self.tableView reloadData];
}

- (Row)rowAtIndexPath:(NSIndexPath*)indexPath {
  return sections_[size_t(indexPath.section)][size_t(indexPath.row)];
}

- (void)doneTapped:(id)__unused sender {
  [self dismissViewControllerAnimated:YES completion:nil];
}

- (void)playTapped:(id)__unused sender {
  void (^handler)(void) = [play_handler_ copy];
  [self dismissViewControllerAnimated:YES
                           completion:^{
                             handler();
                             [handler release];
                           }];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView* __unused)tableView {
  return NSInteger(sections_.size());
}

- (NSInteger)tableView:(UITableView* __unused)tableView numberOfRowsInSection:(NSInteger)section {
  return NSInteger(sections_[size_t(section)].size());
}

- (NSString*)tableView:(UITableView* __unused)tableView titleForHeaderInSection:(NSInteger)section {
  switch (sections_[size_t(section)].front()) {
    case Row::kLobby:
      return NSLocalizedString(@"Room", @"system link view controller: section header");
    case Row::kCreate:
      return NSLocalizedString(@"Private Room", @"system link view controller: section header");
    case Row::kOnline:
    case Row::kNobodyOnline:
      return NSLocalizedString(@"Playing Online Now",
                               @"system link view controller: section header");
    default:
      return nil;
  }
}

- (NSString*)tableView:(UITableView* __unused)tableView titleForFooterInSection:(NSInteger)section {
  switch (sections_[size_t(section)].front()) {
    case Row::kTurnOnOnline:
      return NSLocalizedString(@"System Link plays over the internet, so it needs Online "
                               @"features.",
                               @"system link view controller: footer");
    case Row::kLobby:
      if (!xe_ios_system_link_uses_relay()) {
        return [NSString
            stringWithFormat:NSLocalizedString(@"System Link is set to “%@” in "
                                               @"Settings, so these rooms aren't used.",
                                               @"system link view controller: footer; %@ is "
                                               @"the systemlink_transport setting"),
                             [NSString stringWithUTF8String:cvars::systemlink_transport.c_str()]];
      }
      if (xe_ios_system_link_lobby_has_turn()) {
        return NSLocalizedString(
            @"Play with others running XeniOS on iPhone, iPad or Mac. Players in a room find "
            @"each other automatically and connect directly where their networks allow, "
            @"otherwise through a relay. The in-game menu shows how the room is connected. "
            @"Players in your room can see your IP address and a profile ID.",
            @"system link view controller: footer");
      }
      return NSLocalizedString(
          @"Play with others running XeniOS on iPhone, iPad or Mac. Players in a room find "
          @"each other automatically and connect directly where their networks allow. The "
          @"in-game menu shows how the room is connected. Players in your room can see your IP "
          @"address and a profile ID.",
          @"system link view controller: footer, when the server has no relay");
    case Row::kCreate:
      return NSLocalizedString(@"Share the code with the players you want. Everyone needs this "
                               @"game, and players on another version of it may not see you.",
                               @"system link view controller: footer");
    case Row::kOnline:
    case Row::kNobodyOnline:
      return NSLocalizedString(@"Players in each game's public lobby, updated every minute. "
                               @"Private rooms aren't counted.",
                               @"system link view controller: footer");
    default:
      return nil;
  }
}

- (UITableViewCell*)tableView:(UITableView*)tableView
        cellForRowAtIndexPath:(NSIndexPath*)indexPath {
  static NSString* const kCellIdentifier = @"XeniaIOSSystemLinkCell";
  UITableViewCell* cell = [tableView dequeueReusableCellWithIdentifier:kCellIdentifier];
  if (!cell) {
    cell = [[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle
                                   reuseIdentifier:kCellIdentifier] autorelease];
    cell.backgroundColor = [UIColor secondarySystemGroupedBackgroundColor];
    cell.detailTextLabel.numberOfLines = 2;
    xe_style_table_cell(cell);  // The Mac's row sizes.
  }
  NSString* code = xe_ios_system_link_room(title_id_);
  NSString* title = nil;
  NSString* detail = nil;
  NSString* symbol = nil;
  BOOL checked = NO;
  BOOL button = YES;
  const Row row = [self rowAtIndexPath:indexPath];
  switch (row) {
    case Row::kTurnOnOnline:
      title =
          NSLocalizedString(@"Turn On Online Features", @"system link view controller: button row");
      symbol = @"network";
      break;
    case Row::kLobby:
      title = NSLocalizedString(@"Public Lobby", @"system link view controller: room row");
      detail = NSLocalizedString(@"Everyone playing this game.",
                                 @"system link view controller: room row detail");
      if (NSString* players = [self lobbyPlayersText]) {
        detail = [detail stringByAppendingFormat:@" %@", players];
      }
      symbol = @"globe";
      checked = code == nil;
      break;
    case Row::kPrivate:
      title = [NSString
          stringWithFormat:NSLocalizedString(@"Private Room %@",
                                             @"system link view controller: room row; %@ is "
                                             @"the room code"),
                           code];
      detail = NSLocalizedString(@"Only players with the code.",
                                 @"system link view controller: room row detail");
      symbol = @"lock";
      checked = YES;
      break;
    case Row::kCreate:
      title = NSLocalizedString(@"Create Private Room", @"system link view controller: button row");
      symbol = @"plus.circle";
      break;
    case Row::kJoin:
      title = NSLocalizedString(@"Join with Code…", @"system link view controller: button row");
      symbol = @"keyboard";
      break;
    case Row::kShare:
      title = NSLocalizedString(@"Share Invite…", @"system link view controller: button row");
      symbol = @"square.and.arrow.up";
      break;
    case Row::kOnline: {
      const auto& [title_id, players] = online_[size_t(indexPath.row)];
      title = [self nameForTitleID:title_id];
      detail = PlayersText(players);
      symbol = title_id == title_id_ ? @"person.2.fill" : @"person.2";
      button = NO;
      break;
    }
    case Row::kNobodyOnline:
      title = NSLocalizedString(@"Nobody is playing online right now.",
                                @"system link view controller: row");
      symbol = @"person.2.slash";
      button = NO;
      break;
  }
  cell.textLabel.text = title;
  cell.textLabel.textColor = [XeniaTheme textPrimary];
  cell.detailTextLabel.text = detail;
  cell.detailTextLabel.textColor = [XeniaTheme textSecondary];
  cell.imageView.image = XERowSymbolImage(
      symbol, row == Row::kNobodyOnline ? nil : [XeniaTheme accent]);
  cell.accessoryType = checked ? UITableViewCellAccessoryCheckmark : UITableViewCellAccessoryNone;
  cell.selectionStyle =
      button ? UITableViewCellSelectionStyleDefault : UITableViewCellSelectionStyleNone;
  cell.accessibilityTraits =
      (button ? UIAccessibilityTraitButton : UIAccessibilityTraitStaticText) |
      (checked ? UIAccessibilityTraitSelected : 0);
  return cell;
}

- (void)tableView:(UITableView*)tableView didSelectRowAtIndexPath:(NSIndexPath*)indexPath {
  [tableView deselectRowAtIndexPath:indexPath animated:YES];
  switch ([self rowAtIndexPath:indexPath]) {
    case Row::kTurnOnOnline:
      xe_ios_confirm_turn_on_online_features(self, ^{
        xe_ios_set_online_features_enabled(YES);
        [self reloadRows];
      });
      break;
    case Row::kLobby:
      xe_ios_set_system_link_room(title_id_, nil);
      [self reloadRows];
      break;
    case Row::kPrivate:
      break;
    case Row::kCreate:
      xe_ios_set_system_link_room(title_id_, xe_ios_new_system_link_room_code());
      [self reloadRows];
      [self shareInviteFromView:[tableView cellForRowAtIndexPath:indexPath]];
      break;
    case Row::kJoin:
      [self presentJoinAlert];
      break;
    case Row::kShare:
      [self shareInviteFromView:[tableView cellForRowAtIndexPath:indexPath]];
      break;
    case Row::kOnline:
    case Row::kNobodyOnline:
      break;
  }
}

- (void)presentJoinAlert {
  xe_ios_present_system_link_join_alert(self, title_id_, ^{
    [self reloadRows];
  });
}

- (void)shareInviteFromView:(UIView*)source {
  xe_ios_share_system_link_invite(self, title_id_, game_title_, source);
}

@end

// How many players are in this game's public lobby, or nil while that isn't known.
NSString* xe_ios_system_link_lobby_players_text(uint32_t title_id) {
  if (!xe_ios_system_link_online_titles()) {
    return nil;
  }
  const NSInteger players = xe_ios_system_link_online_players(title_id);
  if (players == 0) {
    return NSLocalizedString(@"Nobody is there now.",
                             @"system link view controller: room row detail, after "
                             @"\"Everyone playing this game.\"");
  }
  if (players == 1) {
    return NSLocalizedString(@"One player is there now.",
                             @"system link view controller: room row detail, after "
                             @"\"Everyone playing this game.\"");
  }
  return [NSString
      localizedStringWithFormat:NSLocalizedString(@"%ld players are there now.",
                                                  @"system link view controller: room row "
                                                  @"detail, after \"Everyone playing this "
                                                  @"game.\"; %ld is how many"),
                                long(players)];
}

void xe_ios_present_system_link_join_alert(UIViewController* presenter, uint32_t title_id,
                                           void (^joined)(void)) {
  void (^joined_copy)(void) = [[joined copy] autorelease];
  __block UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Join a Private Room",
                                                 @"system link view controller: alert title")
                       message:NSLocalizedString(@"Enter the 6-character code you were sent.",
                                                 @"system link view controller: alert message")
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addTextFieldWithConfigurationHandler:^(UITextField* field) {
    field.placeholder = @"ABC123";
    field.autocapitalizationType = UITextAutocapitalizationTypeAllCharacters;
    field.autocorrectionType = UITextAutocorrectionTypeNo;
    field.spellCheckingType = UITextSpellCheckingTypeNo;
    field.font = xe_scaled_monospaced_font(UIFontTextStyleBody, 17.0, UIFontWeightRegular);
  }];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Cancel",
                                                         @"system link view controller: button")
                                 style:UIAlertActionStyleCancel
                               handler:nil]];
  UIAlertAction* join = [UIAlertAction
      actionWithTitle:NSLocalizedString(@"Join", @"system link view controller: button")
                style:UIAlertActionStyleDefault
              handler:^(__unused UIAlertAction* action) {
                NSString* code =
                    xe_ios_normalize_system_link_room_code(alert.textFields.firstObject.text);
                if (!code) {
                  XEPresentOKAlert(
                      presenter,
                      NSLocalizedString(@"Not a Room Code",
                                        @"system link view controller: alert title"),
                      NSLocalizedString(@"Room codes have 6 letters and digits.",
                                        @"system link view controller: alert message"));
                  return;
                }
                xe_ios_set_system_link_room(title_id, code);
                if (joined_copy) {
                  joined_copy();
                }
              }];
  [alert addAction:join];
  alert.preferredAction = join;
  [presenter presentViewController:alert animated:YES completion:nil];
}

void xe_ios_share_system_link_invite(UIViewController* presenter, uint32_t title_id,
                                     NSString* game_title, UIView* source) {
  NSString* code = xe_ios_system_link_room(title_id);
  if (!code) {
    return;
  }
  NSString* text = [NSString
      stringWithFormat:NSLocalizedString(@"Play %1$@ with me over System Link in XeniOS. Room "
                                         @"code: %2$@",
                                         @"System Link invite text; %1$@ is the game, %2$@ the "
                                         @"room code"),
                       xe_ios_public_game_name(title_id)
                           ?: NSLocalizedString(@"a game",
                                                @"Invite text: a game with no name of its own"),
                       code];
  UIActivityViewController* share = [[[UIActivityViewController alloc]
      initWithActivityItems:@[ text, xe_ios_system_link_share_url(title_id, code) ]
      applicationActivities:nil] autorelease];
  share.popoverPresentationController.sourceView = source ?: presenter.view;
  share.popoverPresentationController.sourceRect = (source ?: presenter.view).bounds;
  [presenter presentViewController:share animated:YES completion:nil];
}

void xe_ios_present_system_link_sheet(UIViewController* presenter, NSString* game_title,
                                      uint32_t title_id, void (^play)(void)) {
  XeniaIOSSystemLinkViewController* controller =
      [[XeniaIOSSystemLinkViewController alloc] initWithGameTitle:game_title titleID:title_id];
  controller.playHandler = play;
  XeniaLandscapeNavigationController* navigation =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:controller];
  XEConfigureDestinationPresentation(navigation, presenter.view, CGSizeMake(520.0, 620.0), NO);
  [presenter presentViewController:navigation animated:YES completion:nil];
  [navigation release];
  [controller release];
}

namespace {

// Rows of the Online sheet: a game in the library, one that isn't, and the private-room actions.
enum class OnlineRow { kMine, kOther, kCreate, kJoin, kNatType };

// Library icons in the Online sheet, in points.
constexpr CGFloat kOnlineIconSize = 36.0;
// Box covers in the Online sheet's game rows, in points.
constexpr CGFloat kOnlineCoverWidth = 32.0;
constexpr CGFloat kOnlineCoverHeight = kOnlineCoverWidth * 300.0 / 219.0;

// "● 3 playing", the dot in the online green.
// The Online sheet's games: each title someone plays (`playing`) or has players in its public
// lobby, by the larger count, busiest first.
std::vector<std::pair<uint32_t, NSInteger>> SortedPlaying() {
  NSMutableDictionary<NSNumber*, NSNumber*>* merged = [NSMutableDictionary dictionary];
  NSDictionary<NSNumber*, NSNumber*>* lobbies = xe_ios_system_link_online_titles();
  NSDictionary<NSNumber*, NSNumber*>* playing = xe_ios_system_link_online_playing();
  for (NSDictionary<NSNumber*, NSNumber*>* counts in @[ lobbies ?: @{}, playing ?: @{} ]) {
    for (NSNumber* title_id in counts) {
      merged[title_id] = @(std::max(merged[title_id].integerValue, counts[title_id].integerValue));
    }
  }
  std::vector<std::pair<uint32_t, NSInteger>> online;
  for (NSNumber* title_id in merged) {
    online.emplace_back(title_id.unsignedIntValue, merged[title_id].integerValue);
  }
  std::sort(online.begin(), online.end(), [](const auto& a, const auto& b) {
    return a.second != b.second ? a.second > b.second : a.first < b.first;
  });
  return online;
}

NSAttributedString* PlayingText(NSInteger players) {
  NSString* text =
      players == 1
          ? NSLocalizedString(@"1 playing", @"online view controller: players in a game's lobby")
          : [NSString localizedStringWithFormat:NSLocalizedString(
                                                    @"%ld playing",
                                                    @"online view controller: players in a "
                                                    @"game's lobby; %ld is how many"),
                                                long(players)];
  NSMutableAttributedString* out = [[[NSMutableAttributedString alloc]
      initWithString:@"● "
          attributes:@{NSForegroundColorAttributeName : [XeniaTheme accent]}] autorelease];
  [out appendAttributedString:[[[NSAttributedString alloc]
                                  initWithString:text
                                      attributes:@{
                                        NSForegroundColorAttributeName : [XeniaTheme textSecondary]
                                      }] autorelease]];
  return out;
}

// "● 4 playing", and "· 3 in a public room" when that many are in its public lobby.
NSAttributedString* PlayingText(NSInteger players, NSInteger in_lobby) {
  NSMutableAttributedString* out = [[[NSMutableAttributedString alloc]
      initWithAttributedString:PlayingText(players)] autorelease];
  if (in_lobby > 0) {
    NSString* lobby = [NSString
        localizedStringWithFormat:NSLocalizedString(@" · %ld in a public room",
                                                    @"online view controller: after \"4 "
                                                    @"playing\", players in the game's public "
                                                    @"System Link lobby; %ld is how many"),
                                  long(in_lobby)];
    [out appendAttributedString:[[[NSAttributedString alloc]
                                    initWithString:lobby
                                        attributes:@{
                                          NSForegroundColorAttributeName : [XeniaTheme textSecondary]
                                        }] autorelease]];
  }
  return out;
}

}  // namespace

NSString* xe_ios_game_name_for_title(uint32_t title_id) {
  static NSDictionary<NSString*, NSString*>* names = nil;
  if (!names) {
    names = [LoadGameNames() copy];
  }
  return names[XEFormatTitleIDHexUpper(title_id)] ?: UnnamedGame(title_id);
}

namespace {

enum class StatusRow {
  kState,
  kRoom,
  kShare,
  kLeaveRoom,
  kCreateRoom,
  kJoinRoom,
  kWaiting,
  kDirect,
  kRelayed,
  kNotConnected,
  kOtherVersion,
  kThisGame,
  kOtherGame,
  kNobodyOnline,
};

// Other games listed in the status sheet, at most.
constexpr size_t kMaxStatusOtherGames = 10;

}  // namespace

// The running game's System Link: how it's connected, its room and players, and who's online.
@interface XeniaIOSSystemLinkStatusViewController : XESheetTableViewController
@end

@implementation XeniaIOSSystemLinkStatusViewController {
  XeniaIOSSystemLinkSnapshot snapshot_;
  std::vector<std::vector<StatusRow>> sections_;
  std::vector<std::pair<uint32_t, NSInteger>> others_;
  NSDictionary<NSString*, NSString*>* names_;
}

- (instancetype)init {
  self = [super initWithStyle:UITableViewStyleInsetGrouped];
  if (self) {
    self.title = NSLocalizedString(@"System Link", @"system link view controller: title");
  }
  return self;
}

- (void)dealloc {
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [snapshot_.room_code release];
  [snapshot_.problem release];
  [names_ release];
  [super dealloc];
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.tableView.backgroundColor = [UIColor systemBackgroundColor];
  XESetSheetClose(self, self, @selector(doneTapped:));
  for (NSString* name in @[
         XeniaIOSSystemLinkStatusDidChangeNotification,
         XeniaIOSSystemLinkOnlineDidChangeNotification
       ]) {
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(changed:)
                                                 name:name
                                               object:nil];
  }
  [self reloadRows];
}

- (void)viewWillAppear:(BOOL)animated {
  [super viewWillAppear:animated];
  xe_ios_system_link_keep_online(YES);
}

- (void)viewDidDisappear:(BOOL)animated {
  [super viewDidDisappear:animated];
  xe_ios_system_link_keep_online(NO);
}

- (void)changed:(NSNotification* __unused)note {
  [self reloadRows];
}

- (void)doneTapped:(id)__unused sender {
  [self dismissViewControllerAnimated:YES completion:nil];
}

- (NSString*)nameForTitleID:(uint32_t)title_id {
  if (!names_) {
    names_ = [LoadGameNames() copy];
  }
  return names_[XEFormatTitleIDHexUpper(title_id)] ?: UnnamedGame(title_id);
}

- (void)reloadRows {
  using State = XeniaIOSSystemLinkSnapshot::State;
  [snapshot_.room_code release];
  [snapshot_.problem release];
  snapshot_ = xe_ios_system_link_snapshot();
  [snapshot_.room_code retain];
  [snapshot_.problem retain];
  sections_.clear();
  others_.clear();
  sections_.push_back({StatusRow::kState});
  if (snapshot_.state != State::kOff) {
    std::vector<StatusRow> room{StatusRow::kRoom};
    if (snapshot_.room_code.length) {
      room.push_back(StatusRow::kShare);
    }
    // Rooms change while the game runs, once it's known which game.
    if (snapshot_.title_id && snapshot_.room_code.length) {
      room.insert(room.end(), {StatusRow::kLeaveRoom, StatusRow::kJoinRoom});
    } else if (snapshot_.title_id) {
      room.insert(room.end(), {StatusRow::kCreateRoom, StatusRow::kJoinRoom});
    }
    sections_.push_back(room);
  }
  if (snapshot_.state == State::kOnline) {
    std::vector<StatusRow> players;
    const size_t waiting =
        snapshot_.others - std::min(snapshot_.others, snapshot_.direct + snapshot_.relayed);
    if (!snapshot_.others) {
      players.push_back(StatusRow::kWaiting);
    }
    if (snapshot_.direct) {
      players.push_back(StatusRow::kDirect);
    }
    // No relay is mentioned while the lobby names no TURN server.
    if (snapshot_.relayed && snapshot_.turn) {
      players.push_back(StatusRow::kRelayed);
    }
    if (waiting) {
      players.push_back(StatusRow::kNotConnected);
    }
    if (snapshot_.other_version) {
      players.push_back(StatusRow::kOtherVersion);
    }
    sections_.push_back(players);
  }
  if (xe_ios_system_link_online_titles()) {
    std::vector<StatusRow> online;
    if (snapshot_.title_id) {
      online.push_back(StatusRow::kThisGame);
    }
    for (const auto& game : SortedOnline()) {
      if (game.first != snapshot_.title_id && others_.size() < kMaxStatusOtherGames) {
        others_.push_back(game);
      }
    }
    online.insert(online.end(), others_.size(), StatusRow::kOtherGame);
    sections_.push_back(online.empty() ? std::vector<StatusRow>{StatusRow::kNobodyOnline} : online);
  }
  [self.tableView reloadData];
}

- (StatusRow)rowAtIndexPath:(NSIndexPath*)indexPath {
  return sections_[size_t(indexPath.section)][size_t(indexPath.row)];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView* __unused)tableView {
  return NSInteger(sections_.size());
}

- (NSInteger)tableView:(UITableView* __unused)tableView numberOfRowsInSection:(NSInteger)section {
  return NSInteger(sections_[size_t(section)].size());
}

- (NSString*)tableView:(UITableView* __unused)tableView titleForHeaderInSection:(NSInteger)section {
  switch (sections_[size_t(section)].front()) {
    case StatusRow::kRoom:
      return NSLocalizedString(@"Room", @"system link view controller: section header");
    case StatusRow::kWaiting:
    case StatusRow::kDirect:
    case StatusRow::kRelayed:
    case StatusRow::kNotConnected:
    case StatusRow::kOtherVersion:
      return NSLocalizedString(@"Players in This Room",
                               @"system link status view controller: section header");
    case StatusRow::kThisGame:
    case StatusRow::kOtherGame:
    case StatusRow::kNobodyOnline:
      return NSLocalizedString(@"Playing Online Now",
                               @"system link view controller: section header");
    default:
      return nil;
  }
}

- (NSString*)tableView:(UITableView* __unused)tableView titleForFooterInSection:(NSInteger)section {
  switch (sections_[size_t(section)].front()) {
    case StatusRow::kRoom:
      return snapshot_.others
                 ? NSLocalizedString(@"Changing rooms takes a few seconds. The players in this "
                                     @"room lose their connection to you.",
                                     @"system link status view controller: footer")
                 : NSLocalizedString(@"Changing rooms takes a few seconds.",
                                     @"system link status view controller: footer");
    case StatusRow::kWaiting:
    case StatusRow::kDirect:
    case StatusRow::kRelayed:
    case StatusRow::kNotConnected:
    case StatusRow::kOtherVersion: {
      NSString* privacy =
          NSLocalizedString(@"Players in your room can see your IP address and a profile ID.",
                            @"system link status view controller: footer");
      if (snapshot_.unreachable) {
        return [NSString
            stringWithFormat:@"%@\n\n%@",
                             xe_ios_system_link_unreachable_message(snapshot_.unreachable,
                                                                    snapshot_.nat),
                             privacy];
      }
      return privacy;
    }
    case StatusRow::kThisGame:
    case StatusRow::kOtherGame:
    case StatusRow::kNobodyOnline: {
      const NSInteger here = xe_ios_system_link_online_here();
      if (here > 1) {
        return [NSString
            localizedStringWithFormat:NSLocalizedString(
                                          @"%ld players have XeniOS open with Online features "
                                          @"on, you included. Games list their public lobbies; "
                                          @"private rooms aren't listed.",
                                          @"system link status view controller: footer; %ld is "
                                          @"how many"),
                                      long(here)];
      }
      return NSLocalizedString(@"Players in each game's public lobby, updated every minute. "
                               @"Private rooms aren't counted.",
                               @"system link view controller: footer");
    }
    default:
      return nil;
  }
}

- (UITableViewCell*)tableView:(UITableView*)tableView
        cellForRowAtIndexPath:(NSIndexPath*)indexPath {
  using State = XeniaIOSSystemLinkSnapshot::State;
  const StatusRow row = [self rowAtIndexPath:indexPath];
  const bool count_row =
      row == StatusRow::kDirect || row == StatusRow::kRelayed || row == StatusRow::kNotConnected;
  NSString* identifier = count_row ? @"XeniaIOSSystemLinkStatusCount" : @"XeniaIOSSystemLinkStatus";
  UITableViewCell* cell = [tableView dequeueReusableCellWithIdentifier:identifier];
  if (!cell) {
    cell = [[[UITableViewCell alloc]
          initWithStyle:count_row ? UITableViewCellStyleValue1 : UITableViewCellStyleSubtitle
        reuseIdentifier:identifier] autorelease];
    cell.backgroundColor = [UIColor secondarySystemGroupedBackgroundColor];
    cell.detailTextLabel.numberOfLines = count_row ? 1 : 0;
    cell.textLabel.numberOfLines = 0;
  }
  NSString* title = nil;
  NSString* detail = nil;
  NSString* symbol = nil;
  UIColor* tint = [XeniaTheme accent];
  BOOL button = NO;
  switch (row) {
    case StatusRow::kState:
      switch (snapshot_.state) {
        case State::kOff:
          title = NSLocalizedString(@"Not Started", @"system link status view controller: state");
          detail = NSLocalizedString(@"System Link starts when the game looks for other players.",
                                     @"system link status view controller: state detail");
          symbol = @"network.slash";
          tint = nil;
          break;
        case State::kConnecting:
          title = NSLocalizedString(@"Connecting…", @"system link status view controller: state");
          symbol = @"network";
          tint = nil;
          break;
        case State::kReconnecting:
          title =
              NSLocalizedString(@"Reconnecting…", @"system link status view controller: state");
          detail = NSLocalizedString(@"The server still holds your old connection. Rejoining.",
                                     @"system link status view controller: state detail");
          symbol = @"network";
          tint = nil;
          break;
        case State::kOnline:
          title = NSLocalizedString(@"Online", @"system link status view controller: state");
          detail = NSLocalizedString(@"Connected to the System Link server.",
                                     @"system link status view controller: state detail");
          symbol = @"network";
          break;
        case State::kOffline:
          title = NSLocalizedString(@"Can't Reach the Server",
                                    @"system link status view controller: state");
          detail = NSLocalizedString(@"Still trying. Check your internet connection.",
                                     @"system link status view controller: state detail");
          symbol = @"exclamationmark.triangle.fill";
          tint = [XeniaTheme statusWarning];
          break;
        case State::kRejected:
          title = NSLocalizedString(@"Turned Away", @"system link status view controller: state");
          detail = snapshot_.problem;
          symbol = @"exclamationmark.triangle.fill";
          tint = [XeniaTheme statusWarning];
          break;
      }
      break;
    case StatusRow::kRoom:
      title = xe_ios_system_link_room_name(snapshot_.room_code);
      detail = snapshot_.room_code.length
                   ? NSLocalizedString(@"Only players with the code.",
                                       @"system link view controller: room row detail")
                   : NSLocalizedString(@"Everyone playing this game.",
                                       @"system link view controller: room row detail");
      symbol = snapshot_.room_code.length ? @"lock" : @"globe";
      break;
    case StatusRow::kShare:
      title = NSLocalizedString(@"Share Invite…", @"system link view controller: button row");
      symbol = @"square.and.arrow.up";
      button = YES;
      break;
    case StatusRow::kLeaveRoom:
      title = NSLocalizedString(@"Play in the Public Lobby",
                                @"system link status view controller: button row");
      symbol = @"globe";
      button = YES;
      break;
    case StatusRow::kCreateRoom:
      title = NSLocalizedString(@"Make a Private Room", @"system link view controller: button row");
      symbol = @"lock";
      button = YES;
      break;
    case StatusRow::kJoinRoom:
      title =
          snapshot_.room_code.length
              ? NSLocalizedString(@"Join Another Room…",
                                  @"system link status view controller: button row")
              : NSLocalizedString(@"Join with Code…", @"system link view controller: button row");
      symbol = @"keyboard";
      button = YES;
      break;
    case StatusRow::kWaiting:
      title = NSLocalizedString(@"Waiting for Players", @"system link status view controller: row");
      detail = NSLocalizedString(@"They show up here when they start this game in the same room.",
                                 @"system link status view controller: row detail");
      symbol = @"person.2.slash";
      tint = nil;
      break;
    case StatusRow::kDirect:
      title = NSLocalizedString(@"Connected Directly", @"system link status view controller: row");
      detail = [NSString stringWithFormat:@"%lu", (unsigned long)snapshot_.direct];
      symbol = @"person.2.fill";
      break;
    case StatusRow::kRelayed:
      title = NSLocalizedString(@"Connected Through the Relay",
                                @"system link status view controller: row");
      detail = [NSString stringWithFormat:@"%lu", (unsigned long)snapshot_.relayed];
      symbol = @"arrow.triangle.branch";
      break;
    case StatusRow::kNotConnected:
      title = NSLocalizedString(@"Not Connected Yet", @"system link status view controller: row");
      detail = [NSString
          stringWithFormat:@"%lu", (unsigned long)(snapshot_.others -
                                                   std::min(snapshot_.others,
                                                            snapshot_.direct + snapshot_.relayed))];
      symbol = @"person.crop.circle.badge.questionmark";
      tint = [XeniaTheme statusWarning];
      break;
    case StatusRow::kOtherVersion:
      title =
          NSLocalizedString(@"Different Game Version", @"system link status view controller: row");
      detail = NSLocalizedString(@"Another player runs a different version of this game. Games "
                                 @"usually only see players on the same version.",
                                 @"system link status view controller: row detail");
      symbol = @"exclamationmark.triangle.fill";
      tint = [XeniaTheme statusWarning];
      break;
    case StatusRow::kThisGame: {
      const NSInteger players = xe_ios_system_link_online_players(snapshot_.title_id);
      title = [self nameForTitleID:snapshot_.title_id];
      detail = players ? PlayersText(players)
                       : NSLocalizedString(@"Nobody is in its public lobby.",
                                           @"system link status view controller: row detail");
      symbol = @"person.2.fill";
      break;
    }
    case StatusRow::kOtherGame: {
      const auto& [title_id, players] =
          others_[size_t(indexPath.row) - (snapshot_.title_id ? 1 : 0)];
      title = [self nameForTitleID:title_id];
      detail = PlayersText(players);
      symbol = @"person.2";
      break;
    }
    case StatusRow::kNobodyOnline:
      title = NSLocalizedString(@"Nobody is playing online right now.",
                                @"system link view controller: row");
      symbol = @"person.2.slash";
      tint = nil;
      break;
  }
  cell.textLabel.text = title;
  cell.textLabel.textColor = [XeniaTheme textPrimary];
  cell.detailTextLabel.text = detail;
  cell.detailTextLabel.textColor = [XeniaTheme textSecondary];
  cell.imageView.image = XERowSymbolImage(symbol, tint);
  cell.selectionStyle =
      button ? UITableViewCellSelectionStyleDefault : UITableViewCellSelectionStyleNone;
  cell.accessibilityTraits = button ? UIAccessibilityTraitButton : UIAccessibilityTraitStaticText;
  return cell;
}

- (void)tableView:(UITableView*)tableView didSelectRowAtIndexPath:(NSIndexPath*)indexPath {
  [tableView deselectRowAtIndexPath:indexPath animated:YES];
  UIView* source = [tableView cellForRowAtIndexPath:indexPath] ?: self.view;
  const uint32_t title_id = snapshot_.title_id;
  switch ([self rowAtIndexPath:indexPath]) {
    case StatusRow::kShare:
      if (snapshot_.room_code.length) {
        [self shareRoom:snapshot_.room_code from:source];
      }
      break;
    case StatusRow::kLeaveRoom:
      if (title_id) {
        xe_ios_set_system_link_room(title_id, nil);
      }
      break;
    case StatusRow::kCreateRoom:
      if (title_id) {
        NSString* code = xe_ios_new_system_link_room_code();
        xe_ios_set_system_link_room(title_id, code);
        [self shareRoom:code from:source];
      }
      break;
    case StatusRow::kJoinRoom:
      if (title_id) {
        [self presentJoinAlertForTitleID:title_id];
      }
      break;
    default:
      break;
  }
}

- (void)presentJoinAlertForTitleID:(uint32_t)title_id {
  __block UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Join a Private Room",
                                                 @"system link view controller: alert title")
                       message:NSLocalizedString(@"Enter the 6-character code you were sent.",
                                                 @"system link view controller: alert message")
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addTextFieldWithConfigurationHandler:^(UITextField* field) {
    field.placeholder = @"ABC123";
    field.autocapitalizationType = UITextAutocapitalizationTypeAllCharacters;
    field.autocorrectionType = UITextAutocorrectionTypeNo;
    field.spellCheckingType = UITextSpellCheckingTypeNo;
    field.font = xe_scaled_monospaced_font(UIFontTextStyleBody, 17.0, UIFontWeightRegular);
  }];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Cancel",
                                                         @"system link view controller: button")
                                 style:UIAlertActionStyleCancel
                               handler:nil]];
  UIAlertAction* join = [UIAlertAction
      actionWithTitle:NSLocalizedString(@"Join", @"system link view controller: button")
                style:UIAlertActionStyleDefault
              handler:^(__unused UIAlertAction* action) {
                NSString* code =
                    xe_ios_normalize_system_link_room_code(alert.textFields.firstObject.text);
                if (!code) {
                  XEPresentOKAlert(
                      self,
                      NSLocalizedString(@"Not a Room Code",
                                        @"system link view controller: alert title"),
                      NSLocalizedString(@"Room codes have 6 letters and digits.",
                                        @"system link view controller: alert message"));
                  return;
                }
                xe_ios_set_system_link_room(title_id, code);
              }];
  [alert addAction:join];
  alert.preferredAction = join;
  [self presentViewController:alert animated:YES completion:nil];
}

- (void)shareRoom:(NSString*)code from:(UIView*)source {
  NSString* text = [NSString
      stringWithFormat:NSLocalizedString(@"Play %1$@ with me over System Link in XeniOS. Room "
                                         @"code: %2$@",
                                         @"System Link invite text; %1$@ is the game, %2$@ the "
                                         @"room code"),
                       xe_ios_public_game_name(snapshot_.title_id)
                           ?: NSLocalizedString(@"a game",
                                                @"Invite text: a game with no name of its own"),
                       code];
  UIActivityViewController* share = [[[UIActivityViewController alloc]
      initWithActivityItems:@[ text, xe_ios_system_link_share_url(snapshot_.title_id, code) ]
      applicationActivities:nil] autorelease];
  share.popoverPresentationController.sourceView = source;
  share.popoverPresentationController.sourceRect = source.bounds;
  [self presentViewController:share animated:YES completion:nil];
}

@end

void xe_ios_present_system_link_status_sheet(UIViewController* presenter) {
  XeniaIOSSystemLinkStatusViewController* controller =
      [[XeniaIOSSystemLinkStatusViewController alloc] init];
  XeniaLandscapeNavigationController* navigation =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:controller];
  XEConfigureDestinationPresentation(navigation, presenter.view, CGSizeMake(520.0, 620.0), NO);
  [presenter presentViewController:navigation animated:YES completion:nil];
  [navigation release];
  [controller release];
}
