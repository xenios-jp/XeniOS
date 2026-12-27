/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Xenia Developers. All rights reserved.                      *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_KERNEL_XAM_XAM_LIVE_PARTY_H_
#define XENIA_KERNEL_XAM_XAM_LIVE_PARTY_H_

#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "xenia/kernel/xsession.h"
#include "xenia/net/live_account.h"

namespace xe {
namespace kernel {
namespace xam {

// Parties without Xbox Live, through the profile's account on the lobby
// (xam_live_social). A party lasts across games: up to 8 players and a leader.
// The leader invites friends; an invitee joins by accepting. When the leader is
// in a session friends may join, the members in the same title join it as if
// they had accepted the leader's game invite (the title reads it with
// XInviteGetAcceptedInfo). Titles that ask XAM about the party
// (XamPartyGetUserList) see its members.

// The party the profile at |user_index| is in, with what's known of each
// member's presence (from the lobby's party message, else from friends'
// presence); nothing when it's in none.
std::optional<net::live::PartyState> LiveParty(uint32_t user_index);

// Internal: called by xam_live_social and xam_live_invites.

// A party invite came for the profile at |user_index|.
void LivePartyOnInvite(uint32_t user_index, const net::live::Invite& invite);
// The account's party changed.
void LivePartyChanged(uint32_t user_index);
// Something the party watches changed (friends, presence, the party): follows
// the leader, and sends live_test_party_with's party and invites.
void LivePartyPoll(uint32_t user_index);

// What a member does about the leader's presence. Pure, for tests.
enum class PartyFollowAction {
  kNone,
  kJoin,      // Join the leader's session in the running title.
  kCantJoin,  // The leader is in another title (or none is running): stay.
  // The member invited the leader into its own session: the leader is on
  // the way (accepting moves the whole party), so the member stays.
  kWait,
  // The party was restored at sign-in and the leader was already in this
  // session: don't join by itself.
  kRestored,
};
struct PartyFollowInput {
  uint64_t self = 0;
  const net::live::PartyState* party = nullptr;
  const net::live::Presence* leader = nullptr;  // The leader's presence.
  std::string own_session;       // The session the member is in, if any.
  std::string followed_session;  // The session it last followed.
  uint32_t running_title = 0;    // 0: none.
  // The session the member invited the leader to lately (a game invite),
  // if any.
  std::string invited_leader_to;
  // The party came back with the app at sign-in, and nothing has been
  // followed since.
  bool restored = false;
};
PartyFollowAction DecidePartyFollow(const PartyFollowInput& input);

// XamPartyGetUserList's layout, from the Xenia Netplay fork: a count, then 32
// users. The internal list's users have 8 bytes more.
constexpr uint32_t kPartyMaxUsers = 32;
struct X_PARTY_CUSTOM_DATA {
  xe::be<uint64_t> first;
  xe::be<uint64_t> second;
};
static_assert_size(X_PARTY_CUSTOM_DATA, 0x10);
struct X_PARTY_USER_INFO {
  xe::be<uint64_t> xuid;
  char gamertag[16];
  xe::be<uint32_t> user_index;  // The local profile's, else XUserIndexNone.
  xe::be<uint32_t> nat_type;
  xe::be<uint32_t> title_id;
  xe::be<uint32_t> flags;
  XSESSION_INFO session_info;
  X_PARTY_CUSTOM_DATA custom_data;
};
static_assert_size(X_PARTY_USER_INFO, 0x78);
struct X_PARTY_USER_LIST {
  xe::be<uint32_t> user_count;
  X_PARTY_USER_INFO users[kPartyMaxUsers];
};
static_assert_size(X_PARTY_USER_LIST, 0xF08);
struct X_PARTY_USER_INFO_INTERNAL {
  X_PARTY_USER_INFO info;
  xe::be<uint32_t> peer_id;
  xe::be<uint32_t> mute_mask;
};
static_assert_size(X_PARTY_USER_INFO_INTERNAL, 0x80);
struct X_PARTY_USER_LIST_INTERNAL {
  xe::be<uint32_t> user_count;
  X_PARTY_USER_INFO_INTERNAL users[kPartyMaxUsers];
};
static_assert_size(X_PARTY_USER_LIST_INTERNAL, 0x1008);

// Fills |out| with |party|'s members: |local_xuid| is the profile's online
// XUID at |local_index|, and |own_session| its session's XSESSION_INFO (or
// empty).
void FillPartyUser(const net::live::PartyState& party, size_t member,
                   uint64_t local_xuid, uint32_t local_index,
                   std::span<const uint8_t> own_session,
                   X_PARTY_USER_INFO* out);
// The first signed-in profile in a party, for XAM calls that name none.
std::optional<uint32_t> LivePartyUser();

}  // namespace xam
}  // namespace kernel
}  // namespace xe

#endif  // XENIA_KERNEL_XAM_XAM_LIVE_PARTY_H_
