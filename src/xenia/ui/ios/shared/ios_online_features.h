/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_SHARED_IOS_ONLINE_FEATURES_H_
#define XENIA_UI_IOS_SHARED_IOS_ONLINE_FEATURES_H_

#import <Foundation/Foundation.h>

// The one switch for everything XeniOS fetches or sends over the network: the
// update check, compatibility data, cover art, compatibility discussions and
// reports, and System Link over the internet. Stored in NSUserDefaults; the
// default is a single constant in ios_online_features.mm.
BOOL xe_ios_online_features_enabled(void);
void xe_ios_set_online_features_enabled(BOOL enabled);
// Posted when Online Features is turned on or off (from the UI, on the main thread), so what was
// skipped while it was off (cover and background art) is fetched once it is on.
extern NSNotificationName const XeniaOnlineFeaturesDidChangeNotification;

// Short text for the unavailable state of a feature, e.g. in an alert.
NSString* xe_ios_online_features_off_message(void);

// YES until the notice about online features has been answered, on first launch and
// again once when online features gain something new. Nothing is fetched at launch
// while it is pending.
BOOL xe_ios_online_features_notice_pending(void);
void xe_ios_set_online_features_notice_answered(void);

// Whether this build can send diagnostics at all: it carries an endpoint
// (XeniOSDiagnosticsURL). Without one, nothing asks about diagnostics and
// Settings has no Share Diagnostics switch.
BOOL xe_ios_diagnostics_available(void);

// Share Diagnostics: crash reports and performance statistics
// (ios_diagnostics.h). Off until the user says yes on the question that asks
// only that (the Share Diagnostics sheet) or turns on its switch in Settings >
// Privacy. The answer is kept on the device as {choice, notice version, date};
// only a yes given under the current notice version lets anything be queued or
// sent. Turning Online Features on never turns it on, and turning it off
// leaves Online Features (and what they cover, such as System Link over the
// internet) as they are.
BOOL xe_ios_share_diagnostics_enabled(void);
// Stores the answer under the current notice version, dated now.
void xe_ios_set_share_diagnostics_enabled(BOOL enabled);

// The version of the Share Diagnostics notice this build asks with, starting
// at 1. Every record and batch carries it (as "notice"), never the date.
NSInteger xe_ios_diagnostics_notice_version(void);

// YES while the Share Diagnostics question is to be asked: a build with an
// endpoint, the Online Features notice answered and Online Features on, and no
// answer yet, or a yes given under an older notice version. A no stands.
BOOL xe_ios_diagnostics_question_pending(void);

// Carries over the answer of a build from before diagnostics were opt-in,
// once, at launch before anything diagnostic runs: an explicit no (the
// notice's Don't Send or Turn Off, or the switch off) stays Don't Share and is
// not asked again; a yes, the default or no answer becomes unanswered, to be
// asked with the Share Diagnostics sheet. Empties the outbox, so nothing queued
// under the old notice is sent. Does nothing once an answer is stored.
void xe_ios_diagnostics_migrate_choice(void);

// Online Features and Share Diagnostics both on and a build with a diagnostics
// endpoint: the only state in which diagnostics are recorded for sending or
// sent.
BOOL xe_ios_diagnostics_upload_allowed(void);

// Whether Apple's state reporting may hear the running title, which labels
// MetricKit reports by game. That stays on the device until the system sends it
// with the user's own "Share with App Developers" choice. With a diagnostics
// endpoint it follows upload_allowed; without one there is no Share Diagnostics
// switch, so Online Features on and the first-launch notice answered are enough.
BOOL xe_ios_title_reporting_allowed(void);

#endif  // XENIA_UI_IOS_SHARED_IOS_ONLINE_FEATURES_H_
