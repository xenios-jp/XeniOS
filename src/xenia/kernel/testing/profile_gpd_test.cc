/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Xenia Developers. All rights reserved.                      *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/platform.h"
#include "xenia/base/threading.h"
#include "xenia/cpu/export_resolver.h"
#include "xenia/cpu/testing/xex_fixture.h"
#include "xenia/emulator.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/xam/profile_manager.h"
#include "xenia/kernel/xam/user_profile.h"
#include "xenia/kernel/xam/user_settings.h"
#include "xenia/kernel/xam/user_tracker.h"
#include "xenia/kernel/xam/xam_ordinals.h"
#include "xenia/kernel/xam/xam_state.h"
#include "xenia/kernel/xam/xdbf/gpd_info_profile.h"
#include "xenia/kernel/xam/xdbf/gpd_info_title.h"
#include "xenia/kernel/xthread.h"

#include "third_party/catch/include/catch.hpp"

#if !XE_PLATFORM_WIN32
#include <signal.h>
#include <sys/resource.h>
#endif

namespace xe::kernel::test {

using namespace xe::kernel::xam;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kTitleId = 0x584111F7;
// XPROFILE_TITLE_SPECIFIC1 to 3, up to 1,000 bytes that are the title's own.
constexpr uint32_t kSettingIds[] = {0x63E83FFF, 0x63E83FFE, 0x63E83FFD};

UserSetting MakeSetting(uint32_t id, size_t size, uint8_t fill) {
  return UserSetting(static_cast<UserSettingId>(id),
                     std::vector<uint8_t>(size, fill));
}

// A title's file as a game leaves it: a name, a picture and its settings.
GpdInfoTitle MakeTitle() {
  GpdInfoTitle gpd(kTitleId);
  gpd.AddImage(0x8000, std::vector<uint8_t>(3000, 0x89));
  gpd.AddString(0x8000, u"A title");
  for (const uint32_t id : kSettingIds) {
    const UserSetting setting = MakeSetting(id, 982, uint8_t(id));
    gpd.UpsertSetting(&setting);
  }
  return gpd;
}

bool Holds(GpdInfo& gpd, uint32_t id, size_t size, uint8_t fill) {
  const auto data = gpd.GetSettingData(id);
  return data.size() == size &&
         std::ranges::all_of(data, [fill](uint8_t b) { return b == fill; });
}

template <typename T>
T Get(const std::vector<uint8_t>& file, size_t offset) {
  return xe::load_and_swap<T>(file.data() + offset);
}
template <typename T>
void Set(std::vector<uint8_t>& file, size_t offset, T value) {
  xe::store_and_swap<T>(file.data() + offset, value);
}

// A signed-in profile in a folder of its own.
struct Console {
  explicit Console(const std::function<void(const fs::path&)>& prepare = {}) {
    std::random_device rd;
    root = fs::temp_directory_path() /
           fmt::format("xenia-profile-gpd-test-{}-{}", rd(), rd());
    fs::create_directories(root);
    emulator = std::make_unique<Emulator>("", root / "storage",
                                          root / "content", root / "cache");
    REQUIRE(emulator->Setup(nullptr, nullptr, false, nullptr, nullptr,
                            nullptr) == X_STATUS_SUCCESS);
    X_XAMACCOUNTINFO account = {};
    std::u16string(u"Player").copy(account.gamertag, 6);
    REQUIRE(profiles()->CreateProfile(&account, kXuid));
    REQUIRE(profiles()->CreateProfile(&account, kXuid + 1));
    if (prepare) {
      // The files a mounted folder has are listed once.
      REQUIRE(profiles()->DismountProfile(kXuid));
      prepare(folder());
    }
    profiles()->Login(kXuid, 0);
    REQUIRE(profiles()->GetProfile(uint8_t(0)));
  }
  ~Console() {
    emulator.reset();
    std::error_code ec;
    fs::remove_all(root, ec);
  }

  fs::path folder(uint32_t player = 0) const {
    const std::string xuid = fmt::format("{:016X}", kXuid + player);
    return root / "content" / xuid / "FFFE07D1" / "00010000" / xuid;
  }
  fs::path dashboard(uint32_t player = 0) const {
    return folder(player) / "FFFE07D1.gpd";
  }
  ProfileManager* profiles() const {
    return emulator->kernel_state()->xam_state()->profile_manager();
  }
  UserTracker* tracker() const {
    return emulator->kernel_state()->xam_state()->user_tracker();
  }
  void Save(uint32_t id, size_t size, uint8_t fill) const {
    const UserSetting setting = MakeSetting(id, size, fill);
    tracker()->UpsertSetting(kXuid, kDashboardID, &setting);
  }

  static constexpr uint64_t kXuid = 0xE030000012345678ULL;
  fs::path root;
  std::unique_ptr<Emulator> emulator;
};

}  // namespace

TEST_CASE("A profile file grows past 512 free places", "[gpd]") {
  GpdInfoTitle gpd(kTitleId);
  // Longer each time, so what it leaves is never enough for the next one.
  constexpr size_t kSaves = 990;
  for (size_t size = 1; size <= kSaves; ++size) {
    const UserSetting setting = MakeSetting(kSettingIds[0], size, 1);
    gpd.UpsertSetting(&setting);
    const UserSetting other = MakeSetting(kSettingIds[1], 1000 - size, 2);
    gpd.UpsertSetting(&other);
    if (size < 500 || size > 530) {
      continue;
    }
    CAPTURE(size);
    const auto file = gpd.Serialize();
    REQUIRE(Get<uint32_t>(file, 20) <= Get<uint32_t>(file, 16));
  }
  const auto file = gpd.Serialize();
  GpdInfoTitle read(kTitleId, file);
  REQUIRE(read.IsValid());
  REQUIRE(Holds(read, kSettingIds[0], kSaves, 1));
  REQUIRE(Holds(read, kSettingIds[1], 1000 - kSaves, 2));
  // The free places a reader finds are all in the file's data.
  REQUIRE(read.Serialize() == file);
}

TEST_CASE("A profile file survives a save that fails", "[gpd]") {
#if XE_PLATFORM_WIN32
  WARN("needs a limit on file sizes");
#else
  Console console;
  console.Save(kSettingIds[0], 982, 1);
  const auto before = xe::filesystem::ReadAllBytes(console.dashboard());
  REQUIRE(GpdInfoProfile(before).IsValid());

  // As a full disk does: the first part of the file is still written.
  rlimit limit;
  REQUIRE(getrlimit(RLIMIT_FSIZE, &limit) == 0);
  const auto old_handler = signal(SIGXFSZ, SIG_IGN);
  const rlimit small = {before.size() / 2, limit.rlim_max};
  REQUIRE(setrlimit(RLIMIT_FSIZE, &small) == 0);
  console.Save(kSettingIds[0], 982, 2);
  REQUIRE(setrlimit(RLIMIT_FSIZE, &limit) == 0);
  signal(SIGXFSZ, old_handler);

  REQUIRE(xe::filesystem::ReadAllBytes(console.dashboard()) == before);
  // The next one that fits saves everything.
  console.Save(kSettingIds[1], 982, 3);
  GpdInfoProfile after(xe::filesystem::ReadAllBytes(console.dashboard()));
  REQUIRE(after.IsValid());
  REQUIRE(Holds(after, kSettingIds[0], 982, 2));
  REQUIRE(Holds(after, kSettingIds[1], 982, 3));
#endif
}

TEST_CASE("A profile file survives a drive that refuses the new one", "[gpd]") {
#if XE_PLATFORM_WIN32
  WARN("needs a file that takes everything and keeps nothing");
#else
  Console console;
  console.Save(kSettingIds[0], 982, 1);
  const auto before = xe::filesystem::ReadAllBytes(console.dashboard());
  REQUIRE(GpdInfoProfile(before).IsValid());
  // Writing succeeds there, but not the flush that says it is stored.
  fs::create_symlink("/dev/null", console.folder() / "FFFE07D1.gpd.tmp");
  console.Save(kSettingIds[0], 982, 2);
  REQUIRE_FALSE(fs::is_symlink(console.dashboard()));
  REQUIRE(xe::filesystem::ReadAllBytes(console.dashboard()) == before);
  // The next one, to a file again, saves everything.
  console.Save(kSettingIds[1], 982, 3);
  GpdInfoProfile after(xe::filesystem::ReadAllBytes(console.dashboard()));
  REQUIRE(after.IsValid());
  REQUIRE(Holds(after, kSettingIds[0], 982, 2));
  REQUIRE(Holds(after, kSettingIds[1], 982, 3));
#endif
}

// 584111F7 fills one request for each signed-in player in turn, with a buffer
// for each, and doesn't wait in between. Other titles have their lists on the
// stack.
TEST_CASE("Profile settings are taken when the title asks", "[gpd]") {
  Console console;
  console.profiles()->Login(Console::kXuid + 1, 1);
  auto* kernel_state = console.emulator->kernel_state();
  auto* memory = console.emulator->memory();
  cpu::testing::XexFixture xex;
  const std::vector<uint8_t> xex_bytes = xex.Build();
  auto module = object_ref<UserModule>(new UserModule(kernel_state));
  REQUIRE(module->LoadFromMemoryNamed("title.xex", xex_bytes.data(),
                                      xex_bytes.size()) == X_STATUS_PENDING);
  REQUIRE(module->LoadContinue() == X_STATUS_SUCCESS);
  kernel_state->SetExecutableModule(module);

  constexpr uint32_t kPlayers = 2;
  struct Request {
    X_USER_PROFILE_SETTING setting;
    XAM_OVERLAPPED overlapped[kPlayers];
    xe::be<uint32_t> id;
    xe::be<uint32_t> size;
    uint8_t data[kPlayers][982];
    alignas(8) uint8_t read[2000];
  };
  const uint32_t address = memory->SystemHeapAlloc(sizeof(Request));
  auto* request = memory->TranslateVirtual<Request*>(address);
  uint32_t write_results[kPlayers] = {}, read_result = 0;
  auto thread = object_ref<XHostThread>(new XHostThread(
      kernel_state, 128 * 1024, 0,
      [&]() {
        auto* context = XThread::GetCurrentThread()->thread_state()->context();
        const auto call = [&](uint16_t ordinal,
                              std::initializer_list<uint32_t> arguments) {
          uint32_t n = 3;
          for (const uint32_t argument : arguments) {
            // The ninth and later ones are on the stack.
            if (n <= 10) {
              context->r[n] = argument;
            } else {
              xe::store_and_swap<uint32_t>(
                  memory->TranslateVirtual(uint32_t(context->r[1]) + 0x54 +
                                           (n - 11) * 8),
                  argument);
            }
            ++n;
          }
          console.emulator->export_resolver()
              ->GetExportByOrdinal("xam.xex", ordinal)
              ->function_data.trampoline(context);
          return uint32_t(context->r[3]);
        };
        const auto wait = [&](uint32_t player) {
          while (XOverlappedGetResult(&request->overlapped[player]) ==
                 X_ERROR_IO_PENDING) {
            xe::threading::Sleep(std::chrono::milliseconds(1));
          }
        };
        const auto at = [&](const void* field) {
          return memory->HostToGuestVirtual(field);
        };

        std::memset(request, 0, sizeof(*request));
        for (uint32_t player = 0; player < kPlayers; ++player) {
          std::memset(request->data[player], 0x50 + player,
                      sizeof(request->data[player]));
          request->setting.setting_id = kSettingIds[0];
          request->setting.data.type = X_USER_DATA_TYPE::BINARY;
          request->setting.data.data.binary.size = 982;
          request->setting.data.data.binary.ptr = at(request->data[player]);
          write_results[player] = call(ordinals::XamUserWriteProfileSettings,
                                       {kDashboardID, player, 1, address,
                                        at(&request->overlapped[player])});
        }
        wait(0);
        wait(1);

        request->id = kSettingIds[0];
        request->size = sizeof(request->read);
        read_result = call(
            ordinals::XamUserReadProfileSettings,
            {kDashboardID, 0, 0, 0, 1, at(&request->id), at(&request->size),
             at(request->read), at(&request->overlapped[0])});
        request->id = 0;
        wait(0);
        return 0;
      },
      0));
  REQUIRE(XSUCCEEDED(thread->Create()));
  REQUIRE(xe::threading::Wait(thread->thread(), false) ==
          xe::threading::WaitResult::kSuccess);

  for (uint32_t player = 0; player < kPlayers; ++player) {
    CAPTURE(player);
    REQUIRE(write_results[player] == X_ERROR_IO_PENDING);
    GpdInfoProfile saved(
        xe::filesystem::ReadAllBytes(console.dashboard(player)));
    REQUIRE(saved.IsValid());
    CHECK(Holds(saved, kSettingIds[0], 982, uint8_t(0x50 + player)));
  }
  REQUIRE(read_result == X_ERROR_IO_PENDING);
  const auto* read =
      reinterpret_cast<X_USER_READ_PROFILE_SETTINGS*>(request->read);
  CHECK(read->setting_count == 1);
  CHECK(reinterpret_cast<const X_USER_PROFILE_SETTING*>(read + 1)->setting_id ==
        kSettingIds[0]);
}

}  // namespace xe::kernel::test
