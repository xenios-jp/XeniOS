/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/shared/ios_online_features.h"

#import "xenia/ui/ios/shared/ios_diagnostics_outbox.h"

namespace {

// On unless turned off; the first-launch notice says so before anything is fetched.
constexpr BOOL kOnlineFeaturesDefault = YES;

NSString* const kOnlineFeaturesKey = @"XeniaOnlineFeaturesEnabled";
// The notice revision last answered. 1 covered fetching and reports, 2 added System
// Link, which shows other players the device's IP address and a profile ID.
NSString* const kOnlineFeaturesNoticeKey = @"XeniaOnlineFeaturesNoticeRevision";
constexpr NSInteger kOnlineFeaturesNoticeRevision = 2;
// The Share Diagnostics answer: {"choice": "share" or "dontShare", "notice":
// the notice version it was given under (0 for a no carried over from an
// older build), "date"}. Stays on the device.
NSString* const kDiagnosticsChoiceKey = @"XeniaDiagnosticsChoice";
NSString* const kChoiceShare = @"share";
NSString* const kChoiceDontShare = @"dontShare";
// The version of the Share Diagnostics notice (the sheet's text). Raise it when
// what is sent or kept changes: a yes given under an older one is asked again.
constexpr NSInteger kDiagnosticsNoticeVersion = 1;
// Before diagnostics were opt-in: the switch (on unless set) and whether the
// one-time diagnostics notice was answered. Read once by the migration.
NSString* const kLegacyShareDiagnosticsKey = @"XeniaShareDiagnosticsEnabled";
NSString* const kLegacyDiagnosticsNoticeKey = @"XeniaDiagnosticsNoticeAnswered";

NSDictionary* StoredChoice() {
  NSDictionary* choice =
      [[NSUserDefaults standardUserDefaults] dictionaryForKey:kDiagnosticsChoiceKey];
  if (![choice[@"choice"] isKindOfClass:[NSString class]] ||
      ![choice[@"notice"] isKindOfClass:[NSNumber class]]) {
    return nil;
  }
  return choice;
}

void StoreChoice(NSString* choice, NSInteger notice) {
  [[NSUserDefaults standardUserDefaults] setObject:@{
    @"choice" : choice,
    @"notice" : @(notice),
    @"date" : [NSDate date]
  }
                                            forKey:kDiagnosticsChoiceKey];
}

}  // namespace

BOOL xe_ios_online_features_enabled(void) {
  // Nothing goes online before the first-launch notice has been answered.
  if (xe_ios_online_features_notice_pending()) {
    return NO;
  }
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  if ([defaults objectForKey:kOnlineFeaturesKey] == nil) {
    return kOnlineFeaturesDefault;
  }
  return [defaults boolForKey:kOnlineFeaturesKey];
}

NSNotificationName const XeniaOnlineFeaturesDidChangeNotification =
    @"XeniaOnlineFeaturesDidChangeNotification";

void xe_ios_set_online_features_enabled(BOOL enabled) {
  const BOOL was_enabled = xe_ios_online_features_enabled();
  [[NSUserDefaults standardUserDefaults] setBool:enabled forKey:kOnlineFeaturesKey];
  if (enabled != was_enabled) {
    [[NSNotificationCenter defaultCenter]
        postNotificationName:XeniaOnlineFeaturesDidChangeNotification
                      object:nil];
  }
}

NSString* xe_ios_online_features_off_message(void) {
  return NSLocalizedString(
      @"Online features are turned off. Turn them on in Settings > Privacy.",
      @"Message shown when a feature needs online features turned on");
}

BOOL xe_ios_online_features_notice_pending(void) {
  return [[NSUserDefaults standardUserDefaults] integerForKey:kOnlineFeaturesNoticeKey] <
         kOnlineFeaturesNoticeRevision;
}

void xe_ios_set_online_features_notice_answered(void) {
  [[NSUserDefaults standardUserDefaults] setInteger:kOnlineFeaturesNoticeRevision
                                             forKey:kOnlineFeaturesNoticeKey];
}

BOOL xe_ios_diagnostics_available(void) { return xe_ios_diagnostics_endpoint() != nil; }

BOOL xe_ios_share_diagnostics_enabled(void) {
  NSDictionary* choice = StoredChoice();
  return [choice[@"choice"] isEqualToString:kChoiceShare] &&
         [choice[@"notice"] integerValue] == kDiagnosticsNoticeVersion;
}

void xe_ios_set_share_diagnostics_enabled(BOOL enabled) {
  StoreChoice(enabled ? kChoiceShare : kChoiceDontShare, kDiagnosticsNoticeVersion);
}

NSInteger xe_ios_diagnostics_notice_version(void) { return kDiagnosticsNoticeVersion; }

BOOL xe_ios_diagnostics_question_pending(void) {
  // With Online Features off nothing is sent, so there is nothing to ask yet.
  if (!xe_ios_diagnostics_available() || xe_ios_online_features_notice_pending() ||
      !xe_ios_online_features_enabled()) {
    return NO;
  }
  NSDictionary* choice = StoredChoice();
  return !choice || ([choice[@"choice"] isEqualToString:kChoiceShare] &&
                     [choice[@"notice"] integerValue] < kDiagnosticsNoticeVersion);
}

void xe_ios_diagnostics_migrate_choice(void) {
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  if (StoredChoice()) {
    return;
  }
  id legacy_share = [defaults objectForKey:kLegacyShareDiagnosticsKey];
  if ([legacy_share isKindOfClass:[NSNumber class]] && ![legacy_share boolValue]) {
    // An explicit no stands; no notice was shown for it.
    StoreChoice(kChoiceDontShare, 0);
  }
  [defaults removeObjectForKey:kLegacyShareDiagnosticsKey];
  [defaults removeObjectForKey:kLegacyDiagnosticsNoticeKey];
  // Nothing queued without an answer under this notice is sent later.
  xe_ios_diagnostics_clear_outbox();
}

BOOL xe_ios_diagnostics_upload_allowed(void) {
  return xe_ios_diagnostics_available() && xe_ios_online_features_enabled() &&
         xe_ios_share_diagnostics_enabled();
}

BOOL xe_ios_title_reporting_allowed(void) {
  if (xe_ios_diagnostics_available()) {
    return xe_ios_diagnostics_upload_allowed();
  }
  return xe_ios_online_features_enabled() && !xe_ios_online_features_notice_pending();
}
