/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// The main menu: the Mac menu bar, the iPad menu bar and the hardware keyboard's shortcuts.
// Its commands go down the responder chain to the main view controller, which runs the same
// methods the library's buttons and the in-game menu run, and enables them from the state on
// screen.

#import "xenia/ui/ios/app/ios_main_menu.h"

#import "xenia/ui/ios/app/ios_app_delegate.h"
#import "xenia/ui/ios/app/ios_main_view_controller_private.h"
#include "xenia/ui/ios/app/windowed_app_context_ios.h"
#import "xenia/ui/ios/launcher/ios_game_library_store.h"

#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_microphone.h"

namespace {

UIKeyCommand* XeniaMenuKeyCommand(NSString* title, SEL action, NSString* input,
                                  UIKeyModifierFlags modifiers) {
  return [UIKeyCommand commandWithTitle:title
                                  image:nil
                                 action:action
                                  input:input
                          modifierFlags:modifiers
                           propertyList:nil];
}

UICommand* XeniaMenuCommand(NSString* title, SEL action) {
  return [UICommand commandWithTitle:title image:nil action:action propertyList:nil];
}

UIMenu* XeniaMenuSection(NSArray<UIMenuElement*>* children) {
  return [UIMenu menuWithTitle:@""
                         image:nil
                    identifier:nil
                       options:UIMenuOptionsDisplayInline
                      children:children];
}

// The project's pages, as in Settings > Community.
UIAction* XeniaMenuLink(NSString* title, NSString* url_string) {
  return [UIAction actionWithTitle:title
                             image:nil
                        identifier:nil
                           handler:^(__unused UIAction* action) {
                             [[UIApplication sharedApplication]
                                           openURL:[NSURL URLWithString:url_string]
                                           options:@{}
                                 completionHandler:nil];
                           }];
}

XeniaViewController* XeniaMenuViewController() {
  id delegate = [UIApplication sharedApplication].delegate;
  return [delegate isKindOfClass:[XeniaAppDelegate class]]
             ? [(XeniaAppDelegate*)delegate xeniaViewController]
             : nil;
}

void XeniaBuildMainMenu(id<UIMenuBuilder> builder) {
  UIMenu* settings = XeniaMenuSection(@[
    XeniaMenuKeyCommand(NSLocalizedString(@"Settings…", @"Main menu: opens Settings"),
                        @selector(settingsCommand:), @",", UIKeyModifierCommand),
    XeniaMenuCommand(NSLocalizedString(@"Profile…", @"Main menu: opens the signed-in profile"),
                     @selector(profileCommand:)),
  ]);
  if ([builder menuForIdentifier:UIMenuPreferences]) {
    [builder replaceMenuForIdentifier:UIMenuPreferences withMenu:settings];
  } else {
    [builder insertSiblingMenu:settings afterMenuForIdentifier:UIMenuAbout];
  }

  // Quit closes the open sheets first, which would keep AppKit from quitting (quitCommand:).
  if (xe_host_is_mac()) {
    [builder replaceChildrenOfMenuForIdentifier:UIMenuQuit
                              fromChildrenBlock:^NSArray<UIMenuElement*>*(
                                  NSArray<UIMenuElement*>* children) {
                                NSMutableArray<UIMenuElement*>* quit = [NSMutableArray array];
                                for (UIMenuElement* element in children) {
                                  UIKeyCommand* command = (UIKeyCommand*)element;
                                  if ([element isKindOfClass:[UIKeyCommand class]] &&
                                      command.action == NSSelectorFromString(@"terminate:")) {
                                    element =
                                        XeniaMenuKeyCommand(command.title, @selector(quitCommand:),
                                                            command.input, command.modifierFlags);
                                  }
                                  [quit addObject:element];
                                }
                                return quit;
                              }];
  }

  // Import Copy takes Open's ⌘O: games are added to the library, not opened as documents. A Mac
  // plays games where they are, so there ⌘O adds them without copying.
  for (UIMenuIdentifier identifier in @[ UIMenuOpen, UIMenuOpenRecent ]) {
    [builder removeMenuForIdentifier:identifier];
  }
  NSArray<UIMenuElement*>* add_items =
      xe_host_is_mac()
          ? @[
              XeniaMenuKeyCommand(
                  NSLocalizedString(@"Add Games…", @"Main menu: adds games and folders of games (Mac)"),
                  @selector(linkFolderCommand:), @"o", UIKeyModifierCommand),
              XeniaMenuCommand(
                  NSLocalizedString(@"Manage Folders…", @"Main menu: the linked folders"),
                  @selector(linkedFoldersCommand:)),
            ]
          : @[
              XeniaMenuKeyCommand(
                  NSLocalizedString(@"Import Copy…", @"Main menu: copies a game into the app"),
                  @selector(importGameCommand:), @"o", UIKeyModifierCommand),
              XeniaMenuKeyCommand(
                  NSLocalizedString(@"Link Folder…", @"Main menu: links a folder of games"),
                  @selector(linkFolderCommand:), @"o", UIKeyModifierCommand | UIKeyModifierShift),
              XeniaMenuCommand(
                  NSLocalizedString(@"Manage Folders…", @"Main menu: the linked folders"),
                  @selector(linkedFoldersCommand:)),
            ];
  [builder insertChildMenu:XeniaMenuSection(@[
             XeniaMenuSection(add_items),
             XeniaMenuSection(@[ XeniaMenuKeyCommand(
                 NSLocalizedString(@"Refresh Library", @"Main menu: scans the library again"),
                 @selector(refreshLibraryCommand:), @"r", UIKeyModifierCommand) ]),
             XeniaMenuSection(@[
               XeniaMenuCommand(NSLocalizedString(@"Open Dashboard",
                                                  @"Main menu: starts the Xbox 360 Dashboard"),
                                @selector(dashboardCommand:)),
               XeniaMenuCommand(
                   NSLocalizedString(@"System Software…", @"Main menu: the System Software page"),
                   @selector(systemSoftwareCommand:)),
             ]),
           ])
      atStartOfMenuForIdentifier:UIMenuFile];

  [builder insertSiblingMenu:XeniaMenuSection(@[ XeniaMenuKeyCommand(
                                 NSLocalizedString(@"Search Library", @"Main menu: Search"),
                                 @selector(searchLibraryCommand:), @"f", UIKeyModifierCommand) ])
      afterMenuForIdentifier:UIMenuStandardEdit];
  // Text editing beyond copy and paste means nothing here: the only text is search and names.
  for (UIMenuIdentifier identifier in @[
         UIMenuSpelling, UIMenuSubstitutions, UIMenuTransformations, UIMenuSpeech, UIMenuLookup,
         UIMenuLearn, UIMenuShare, UIMenuAutoFill
       ]) {
    [builder removeMenuForIdentifier:identifier];
  }

  // The in-game menu's microphone choices, while it offers them.
  UIDeferredMenuElement* microphone = [UIDeferredMenuElement elementWithUncachedProvider:^(void (
      ^completion)(NSArray<UIMenuElement*>*)) {
    XeniaViewController* view_controller = XeniaMenuViewController();
    if (!view_controller.gameRunning ||
        ![view_controller.inGameMenuOverlay isActionEnabled:XeniaIOSInGameMenuActionMicrophone]) {
      completion(@[]);
      return;
    }
    completion(
        @[ [UIMenu menuWithTitle:NSLocalizedString(@"Microphone", @"Main menu: voice chat input")
                        children:xe_ios_microphone_new_menu().children] ]);
  }];
  // Friends is in the Game menu off the Mac. A Mac keeps it in the Window menu (⇧⌘F), in a game
  // and in the library alike, as the toolbar's Friends item opens it there.
  UIMenuElement* friends_in_game =
      xe_host_is_mac()
          ? XeniaMenuSection(@[])
          : XeniaMenuCommand(NSLocalizedString(@"Friends…", @"Main menu: the Online panel"),
                             @selector(friendsCommand:));
  if (xe_host_is_mac()) {
    // Friends and Public Games, as the Library's toolbar buttons are, with Friends' shortcut.
    [builder insertChildMenu:XeniaMenuSection(@[
      XeniaMenuKeyCommand(NSLocalizedString(@"Friends", @"Main menu: the Online panel (Mac)"),
                          @selector(friendsCommand:), @"f",
                          UIKeyModifierCommand | UIKeyModifierShift),
      XeniaMenuCommand(NSLocalizedString(@"Public Games", @"Main menu: Public Games page (Mac)"),
                       @selector(publicGamesCommand:))
    ])
        atStartOfMenuForIdentifier:UIMenuWindow];
    // View ▸ Sort By: the toolbar's Sort By menu, current choice checked, in the library only.
    UIDeferredMenuElement* sort = [UIDeferredMenuElement
        elementWithUncachedProvider:^(void (^completion)(NSArray<UIMenuElement*>*)) {
          XeniaViewController* view_controller = XeniaMenuViewController();
          // Library commands (Refresh Library's test): no game, no sheet, the library shown.
          UIMenu* sort_menu =
              [view_controller canPerformAction:@selector(refreshLibraryCommand:) withSender:nil]
                  ? view_controller.launcherOverlayView.sortMenu
                  : nil;
          completion(sort_menu ? @[ sort_menu ] : @[]);
        }];
    [builder insertChildMenu:XeniaMenuSection(@[ sort ]) atEndOfMenuForIdentifier:UIMenuView];
    // View ▸ the Library's game panel (⌥⌘I, as an inspector) and its tabs (⌘1 to ⌘4).
    NSArray<NSString*>* tab_titles = @[
      NSLocalizedString(@"Patches", @"Main menu: the game panel's Patches tab (Mac)"),
      NSLocalizedString(@"Settings", @"Main menu: the game panel's Settings tab (Mac)"),
      NSLocalizedString(@"Content", @"Main menu: the game panel's Content tab (Mac)"),
      NSLocalizedString(@"Online", @"Main menu: the game panel's Online tab (Mac)"),
    ];
    NSMutableArray<UIMenuElement*>* panel = [NSMutableArray array];
    [panel addObject:XeniaMenuKeyCommand(
                         NSLocalizedString(@"Hide Game Panel",
                                           @"Main menu: hides the Library's game panel (Mac)"),
                         @selector(toggleGamePanelCommand:), @"i",
                         UIKeyModifierCommand | UIKeyModifierAlternate)];
    for (NSUInteger tab = 0; tab < tab_titles.count; ++tab) {
      [panel addObject:[UIKeyCommand commandWithTitle:tab_titles[tab]
                                                image:nil
                                               action:@selector(gamePanelTabCommand:)
                                                input:[NSString stringWithFormat:@"%lu",
                                                                                 (unsigned long)(tab + 1)]
                                        modifierFlags:UIKeyModifierCommand
                                         propertyList:@(tab)]];
    }
    [builder insertChildMenu:XeniaMenuSection(panel) atEndOfMenuForIdentifier:UIMenuView];
  }

  UIMenu* game = [UIMenu
      menuWithTitle:NSLocalizedString(@"Game", @"Main menu: the running game")
              image:nil
         identifier:@"com.xenios.menu.game"
            options:0
           children:@[
             XeniaMenuSection(@[
               XeniaMenuKeyCommand(
                   NSLocalizedString(@"Show Game Menu", @"Main menu: opens the in-game menu"),
                   @selector(gameMenuCommand:), UIKeyInputEscape, 0),
               XeniaMenuKeyCommand(NSLocalizedString(@"Pause", @"Main menu: pauses the game"),
                                   @selector(pauseCommand:), @"p", UIKeyModifierCommand),
             ]),
             XeniaMenuSection(@[
               XeniaMenuCommand(
                   NSLocalizedString(@"Graphics…", @"Main menu: the game's graphics settings"),
                   @selector(graphicsCommand:)),
               [UIMenu menuWithTitle:NSLocalizedString(@"Controllers",
                                                       @"Main menu: who plays with which controller")
                            children:@[ XeniaControllersMenuElement() ]],
               microphone,
             ]),
             XeniaMenuSection(@[
               XeniaMenuCommand(NSLocalizedString(@"Achievements…", @"Main menu: achievements"),
                                @selector(achievementsCommand:)),
               friends_in_game,
               XeniaMenuKeyCommand(NSLocalizedString(@"Log", @"Main menu: the live emulator log"),
                                   @selector(liveLogCommand:), @"l",
                                   UIKeyModifierCommand | UIKeyModifierAlternate),
             ]),
             XeniaMenuSection(@[ XeniaMenuKeyCommand(
                 NSLocalizedString(@"Quit Game", @"Main menu: stops the game"),
                 @selector(quitGameCommand:), @".", UIKeyModifierCommand) ]),
           ]];
  [builder insertSiblingMenu:game afterMenuForIdentifier:UIMenuView];

  [builder replaceChildrenOfMenuForIdentifier:UIMenuHelp
                            fromChildrenBlock:^NSArray<UIMenuElement*>*(
                                __unused NSArray<UIMenuElement*>* children) {
                              return @[
                                XeniaMenuLink(NSLocalizedString(@"XeniOS Website",
                                                                @"Main menu: opens xenios.jp"),
                                              @"https://xenios.jp"),
                                XeniaMenuLink(@"Discord", @"https://xenios.jp/discord"),
                                XeniaMenuLink(@"GitHub", @"https://github.com/xenios-jp/XeniOS"),
                              ];
                            }];
}

}  // namespace

UIMenu* XeniaControllersMenu() {
  return [UIMenu menuWithTitle:NSLocalizedString(@"Controllers",
                                                 @"Main menu: who plays with which controller")
                      children:XeniaControllersMenuChildren()];
}

UIMenuElement* XeniaControllersMenuElement() {
  return [UIDeferredMenuElement elementWithUncachedProvider:^(void (^completion)(
                                                                  NSArray<UIMenuElement*>*)) {
    completion(XeniaControllersMenuChildren());
  }];
}

NSArray<UIMenuElement*>* XeniaControllersMenuChildren() {
  XeniaViewController* view_controller = XeniaMenuViewController();
  xe::ui::IOSWindowedAppContext* app_context = view_controller.appContext;
  if (!view_controller.gameRunning || !app_context) {
    UIAction* idle = [UIAction
        actionWithTitle:NSLocalizedString(@"Players Are Chosen in a Game",
                                          @"Main menu: Controllers with no game running")
                  image:nil
             identifier:nil
                handler:^(__unused UIAction* action){
                }];
    idle.attributes = UIMenuElementAttributesDisabled;
    return @[ idle ];
  }
  const std::vector<xe::ui::IOSInputDevice> devices = app_context->InputDevices();
  NSMutableArray<UIMenuElement*>* players = [NSMutableArray array];
  for (int player = 0; player < 4; ++player) {
    NSMutableArray<NSString*>* names = [NSMutableArray array];
    NSMutableArray<UIMenuElement*>* choices = [NSMutableArray array];
    // By value: a block keeps a reference as one, and the handler outlives the list.
    for (xe::ui::IOSInputDevice device : devices) {
      NSString* name = [NSString stringWithUTF8String:device.name.c_str()] ?: @"";
      const bool here = device.player == player;
      if (here) {
        [names addObject:name];
      }
      // Choosing a device moves it to this player; choosing it again disconnects it.
      UIAction* choice = [UIAction actionWithTitle:name
                                             image:nil
                                        identifier:nil
                                           handler:^(__unused UIAction* action) {
                                             XeniaMenuViewController().appContext
                                                 ->SetInputDevicePlayer(device,
                                                                        here ? -1 : player);
                                           }];
      choice.state = here ? UIMenuElementStateOn : UIMenuElementStateOff;
      [choices addObject:choice];
    }
    if (!choices.count) {
      UIAction* none = [UIAction
          actionWithTitle:NSLocalizedString(@"No Controllers", @"Main menu: no input devices")
                    image:nil
               identifier:nil
                  handler:^(__unused UIAction* action){
                  }];
      none.attributes = UIMenuElementAttributesDisabled;
      [choices addObject:none];
    }
    NSString* title = [NSString
        stringWithFormat:NSLocalizedString(@"Player %d", @"Main menu: a controller slot"),
                         player + 1];
    UIMenu* menu = [UIMenu menuWithTitle:title children:choices];
    menu.subtitle = names.count ? [names componentsJoinedByString:@", "]
                                : NSLocalizedString(@"None", @"Main menu: no controller");
    [players addObject:menu];
  }
  return players;
}

void XeniaInstallMainMenu() {
  UIMainMenuSystemConfiguration* configuration =
      [[[UIMainMenuSystemConfiguration alloc] init] autorelease];
  // One window, no documents, nothing to print or format; Search Library replaces Find.
  configuration.newScenePreference = UIMenuSystemElementGroupPreferenceRemoved;
  configuration.documentPreference = UIMenuSystemElementGroupPreferenceRemoved;
  configuration.printingPreference = UIMenuSystemElementGroupPreferenceRemoved;
  configuration.findingPreference = UIMenuSystemElementGroupPreferenceRemoved;
  configuration.toolbarPreference = UIMenuSystemElementGroupPreferenceRemoved;
  configuration.sidebarPreference = UIMenuSystemElementGroupPreferenceRemoved;
  configuration.inspectorPreference = UIMenuSystemElementGroupPreferenceRemoved;
  configuration.textFormattingPreference = UIMenuSystemElementGroupPreferenceRemoved;
  [UIMainMenuSystem.sharedSystem setBuildConfiguration:configuration
                                          buildHandler:^(id<UIMenuBuilder> builder) {
                                            XeniaBuildMainMenu(builder);
                                          }];
}

@implementation XeniaViewController (MainMenu)

// Library commands work from the library with nothing over it.
- (BOOL)libraryCommandsAvailable {
  return !self.gameRunning && !self.gameStopInProgress && !self.presentedViewController &&
         self.launcherOverlayView && !self.launcherOverlayView.hidden;
}

// In-game commands work over the game itself or its menu, not over a sheet.
- (BOOL)gameCommandsAvailable {
  return self.gameRunning && !self.gameStopInProgress && !self.presentedViewController;
}

- (BOOL)canPerformAction:(SEL)action withSender:(id)sender {
  if (action == @selector(settingsCommand:)) {
    return !self.gameStopInProgress && !self.presentedViewController;
  }
  if (action == @selector(profileCommand:) || action == @selector(importGameCommand:) ||
      action == @selector(linkFolderCommand:) || action == @selector(linkedFoldersCommand:) ||
      action == @selector(refreshLibraryCommand:) || action == @selector(dashboardCommand:) ||
      action == @selector(systemSoftwareCommand:)) {
    return [self libraryCommandsAvailable];
  }
  if (action == @selector(toggleGamePanelCommand:)) {
    return xe_host_is_mac() && [self libraryCommandsAvailable];
  }
  if (action == @selector(gamePanelTabCommand:)) {
    return xe_host_is_mac() && [self libraryCommandsAvailable] &&
           self.launcherOverlayView.inspectorShown;
  }
  if (action == @selector(searchLibraryCommand:)) {
    return [self libraryCommandsAvailable] && self.launcherOverlayView.searchAvailable &&
           !self.launcherOverlayView.showsGameDetail;
  }
  // Esc reaches the in-game menu and sheets as a key press when this is off (see
  // ios_main_keyboard.mm), so it is on only while the game itself has the keyboard.
  if (action == @selector(gameMenuCommand:)) {
    return [self gameCommandsAvailable] && self.launcherOverlayView.hidden &&
           self.inGameMenuOverlay.hidden;
  }
  if (action == @selector(pauseCommand:)) {
    return [self gameCommandsAvailable] &&
           [self.inGameMenuOverlay isActionEnabled:XeniaIOSInGameMenuActionPauseEmulator];
  }
  if (action == @selector(graphicsCommand:)) {
    return [self gameCommandsAvailable] &&
           [self.inGameMenuOverlay isActionEnabled:XeniaIOSInGameMenuActionGraphics];
  }
  if (action == @selector(achievementsCommand:)) {
    return [self gameCommandsAvailable] &&
           [self.inGameMenuOverlay isActionEnabled:XeniaIOSInGameMenuActionAchievements];
  }
  if (action == @selector(publicGamesCommand:)) {
    return !self.gameRunning && [self libraryCommandsAvailable];
  }
  if (action == @selector(friendsCommand:)) {
    if (xe_host_is_mac() && !self.gameRunning) {
      return [self libraryCommandsAvailable];
    }
    return [self gameCommandsAvailable] &&
           [self.inGameMenuOverlay isActionEnabled:XeniaIOSInGameMenuActionFriends];
  }
  if (action == @selector(liveLogCommand:)) {
    return [self gameCommandsAvailable] &&
           [self.inGameMenuOverlay isActionEnabled:XeniaIOSInGameMenuActionLiveLog];
  }
  if (action == @selector(quitGameCommand:)) {
    return self.gameRunning && !self.gameStopInProgress &&
           [self.inGameMenuOverlay isActionEnabled:XeniaIOSInGameMenuActionExit];
  }
  return [super canPerformAction:action withSender:sender];
}

- (void)validateCommand:(UICommand*)command {
  [super validateCommand:command];
  if (command.action == @selector(pauseCommand:)) {
    command.title = self.inGameMenuOverlay.emulatorPaused
                        ? NSLocalizedString(@"Resume", @"Main menu: resumes the paused game")
                        : NSLocalizedString(@"Pause", @"Main menu: pauses the game");
  }
  if (command.action == @selector(toggleGamePanelCommand:)) {
    command.title =
        self.launcherOverlayView.inspectorShown
            ? NSLocalizedString(@"Hide Game Panel",
                                @"Main menu: hides the Library's game panel (Mac)")
            : NSLocalizedString(@"Show Game Panel",
                                @"Main menu: shows the Library's game panel (Mac)");
  }
  if (command.action == @selector(gamePanelTabCommand:)) {
    command.state = [command.propertyList integerValue] == self.launcherOverlayView.inspectorTab
                        ? UIMenuElementStateOn
                        : UIMenuElementStateOff;
  }
}

- (void)settingsCommand:(id)__unused sender {
  [self hideInGameMenuOverlay];
  [self openSettingsTapped:nil];
}

- (void)profileCommand:(id)__unused sender {
  [self openProfileTapped:nil];
}

- (void)importGameCommand:(id)__unused sender {
  [self.documentImportCoordinator presentGameImportPicker];
}

- (void)linkFolderCommand:(id)__unused sender {
  [self.documentImportCoordinator presentExternalLibraryFolderPicker];
}

- (void)linkedFoldersCommand:(id)__unused sender {
  [self presentExternalFoldersSheet];
}

- (void)refreshLibraryCommand:(id)__unused sender {
  // Asked for: every folder is listed, not only those whose dates changed.
  xe::ui::RequestIOSLibraryFullListing();
  [self refreshImportedGamesAsync];
}

- (void)dashboardCommand:(id)__unused sender {
  [self openDashboardAtPath:nil];
}

- (void)systemSoftwareCommand:(id)__unused sender {
  [self openSystemSoftware];
}

- (void)toggleGamePanelCommand:(id)__unused sender {
  XeniaIOSLauncherOverlayView* library = self.launcherOverlayView;
  [library setInspectorShown:!library.inspectorShown animated:YES];
}

- (void)gamePanelTabCommand:(UICommand*)sender {
  [self.launcherOverlayView selectInspectorTab:[sender.propertyList integerValue]];
}

- (void)searchLibraryCommand:(id)__unused sender {
  [self.launcherOverlayView activateControllerFocusTarget:XeniaIOSLauncherFocusTargetSearch];
}

- (void)gameMenuCommand:(id)__unused sender {
  [self showInGameMenuOverlayAnimated:YES];
}

// The in-game menu's Pause button, with the menu up to say the game is paused and to resume it.
- (void)pauseCommand:(id)__unused sender {
  [self showInGameMenuOverlayAnimated:YES];
  [self.inGameMenuOverlay performAction:XeniaIOSInGameMenuActionPauseEmulator];
}

- (void)graphicsCommand:(id)__unused sender {
  [self.inGameMenuOverlay performAction:XeniaIOSInGameMenuActionGraphics];
}

- (void)achievementsCommand:(id)__unused sender {
  [self.inGameMenuOverlay performAction:XeniaIOSInGameMenuActionAchievements];
}

- (void)publicGamesCommand:(id)__unused sender {
  [self presentPublicGames];
}

- (void)friendsCommand:(id)__unused sender {
  if (!self.gameRunning) {
    [self presentOnlineSheetWithCompletion:nil];
    return;
  }
  [self.inGameMenuOverlay performAction:XeniaIOSInGameMenuActionFriends];
}

- (void)liveLogCommand:(id)__unused sender {
  [self.inGameMenuOverlay performAction:XeniaIOSInGameMenuActionLiveLog];
}

// As the in-game menu's Quit: a game the dashboard started asks where to go.
- (void)quitGameCommand:(id)__unused sender {
  [self.inGameMenuOverlay performAction:XeniaIOSInGameMenuActionExit];
}

@end
