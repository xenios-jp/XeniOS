/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Xenia Developers. All rights reserved.                      *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/cvar.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/mutex.h"
#include "xenia/base/platform.h"
#include "xenia/base/threading.h"
#include "xenia/cpu/export_resolver.h"
#include "xenia/cpu/testing/xex_fixture.h"
#include "xenia/emulator.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/xam/achievement_manager.h"
#include "xenia/kernel/xam/content_manager.h"
#include "xenia/kernel/xam/profile_manager.h"
#include "xenia/kernel/xam/user_profile.h"
#include "xenia/kernel/xam/user_settings.h"
#include "xenia/kernel/xam/user_tracker.h"
#include "xenia/kernel/xam/xam_content_device.h"
#include "xenia/kernel/xam/xam_ordinals.h"
#include "xenia/kernel/xam/xam_state.h"
#include "xenia/kernel/xam/xdbf/gpd_info_profile.h"
#include "xenia/kernel/xam/xdbf/gpd_info_title.h"
#include "xenia/kernel/xam/xdbf/spa_info.h"
#include "xenia/kernel/xthread.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/virtual_file_system.h"

#include "third_party/catch/include/catch.hpp"

DECLARE_string(logged_profile_slot_0_xuid);
DECLARE_string(logged_profile_slot_1_xuid);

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

// A title's own data: its id and two achievements, for 10 and 20 points.
std::vector<uint8_t> MakeSpa() {
  std::vector<uint8_t> header(sizeof(XdbfSectionHeader) +
                              sizeof(TitleHeaderData));
  Set(header, 0, kXdbfSignatureXthd);
  Set(header, 4, uint32_t(1));
  Set(header, sizeof(XdbfSectionHeader), kTitleId);
  Set(header, sizeof(XdbfSectionHeader) + 4, uint32_t(1));
  std::vector<uint8_t> achievements(sizeof(XdbfSectionHeaderEx) +
                                    2 * sizeof(AchievementTableEntry));
  Set(achievements, 0, kXdbfSignatureXach);
  Set(achievements, 4, uint32_t(1));
  Set(achievements, 12, uint16_t(2));
  for (uint16_t i = 0; i < 2; ++i) {
    const size_t entry =
        sizeof(XdbfSectionHeaderEx) + i * sizeof(AchievementTableEntry);
    Set(achievements, entry, uint16_t(i + 1));
    Set(achievements, entry + 12, uint16_t(10 * (i + 1)));
  }
  std::vector<uint8_t> spa(sizeof(XdbfHeader) + 2 * sizeof(XdbfEntry));
  Set(spa, 0, kXdbfSignatureXdbf);
  Set(spa, 4, uint32_t(0x10000));
  Set(spa, 8, uint32_t(2));
  Set(spa, 12, uint32_t(2));
  size_t entry = sizeof(XdbfHeader);
  uint32_t offset = 0;
  for (const auto& [id, data] : {std::pair(kXdbfIdXach, &achievements),
                                 std::pair(kXdbfIdXthd, &header)}) {
    Set(spa, entry, uint16_t(SpaSection::kMetadata));
    Set(spa, entry + 2, id);
    Set(spa, entry + 10, offset);
    Set(spa, entry + 14, uint32_t(data->size()));
    entry += sizeof(XdbfEntry);
    offset += uint32_t(data->size());
    spa.insert(spa.end(), data->begin(), data->end());
  }
  return spa;
}

// A signed-in profile in a folder of its own.
struct Console {
  explicit Console(const std::function<void(const fs::path&)>& prepare = {}) {
    std::random_device rd;
    root = fs::temp_directory_path() /
           fmt::format("xenia-profile-gpd-test-{}-{}", rd(), rd());
    fs::create_directories(root);
    Start();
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

  void Start() {
    emulator.reset();
    emulator = std::make_unique<Emulator>("", root / "storage",
                                          root / "content", root / "cache");
    REQUIRE(emulator->Setup(nullptr, nullptr, false, nullptr, nullptr,
                            nullptr) == X_STATUS_SUCCESS);
  }

  // With all that was saved in it.
  fs::path folder(uint32_t player = 0) const {
    profiles()->WaitForSaves();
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

TEST_CASE("A profile file that is cut short keeps what is whole", "[gpd]") {
  const auto file = MakeTitle().Serialize();
  REQUIRE_FALSE(GpdInfoTitle(kTitleId, file).is_damaged());
  size_t most = 0;
  // Every size in the last part, some of the others.
  for (size_t size = 0; size < file.size();
       size += size + 5000 < file.size() ? 97 : 1) {
    CAPTURE(size);
    // Exactly as long as what is there, for the address sanitizer.
    const std::vector<uint8_t> cut(file.begin(), file.begin() + size);
    GpdInfoTitle gpd(kTitleId, cut);
    size_t kept = 0;
    for (const uint32_t id : kSettingIds) {
      if (gpd.GetSetting(id)) {
        REQUIRE(Holds(gpd, id, 982, uint8_t(id)));
        ++kept;
      }
    }
    if (const auto image = gpd.GetImage(0x8000); !image.empty()) {
      REQUIRE(image.size() == 3000);
      REQUIRE(std::ranges::count(image, 0x89) == 3000);
      ++kept;
    }
    REQUIRE(kept >= most);
    most = kept;
    REQUIRE(gpd.IsValid() == (kept != 0));
    if (gpd.IsValid()) {
      REQUIRE(gpd.is_damaged());
      REQUIRE_FALSE(GpdInfoTitle(kTitleId, gpd.Serialize()).is_damaged());
    }
  }
  REQUIRE(most == 3);  // All but the setting that was cut.
}

TEST_CASE("A profile file with wrong tables keeps its entries", "[gpd]") {
  auto title = MakeTitle();
  // A free place before the end.
  const UserSetting longer = MakeSetting(kSettingIds[0], 990, 1);
  title.UpsertSetting(&longer);
  const auto file = title.Serialize();
  const size_t entry_count = 8, entry_used = 12, free_count = 16,
               free_used = 20;
  const size_t entry = sizeof(XdbfHeader);
  const uint32_t entries = Get<uint32_t>(file, entry_used);
  const size_t next = entry + entries * sizeof(XdbfEntry);
  const size_t free =
      entry + Get<uint32_t>(file, entry_count) * sizeof(XdbfEntry);
  REQUIRE(Get<uint32_t>(file, free_used) == 2);
  const uint32_t end = Get<uint32_t>(file, free + 8);
  enum Outcome { kWhole, kOneLost, kPartlyWrong, kNothing };
  const struct {
    const char* what;
    std::vector<std::pair<size_t, uint32_t>> changes;
    Outcome outcome;
  } cases[] = {
      {"nothing", {}, kWhole},
      {"signature", {{0, 0}}, kNothing},
      {"no entries at all", {{entry_count, 0xFFFFFFFF}}, kNothing},
      {"data after the end", {{free_count, 0x20000000}}, kNothing},
      {"more entries than places", {{entry_used, 513}}, kPartlyWrong},
      {"entries past the end", {{entry_used, 0xFFFFFFFF}}, kPartlyWrong},
      // As up to 2.4.7.
      {"more free places than room", {{free_used, 1024}}, kWhole},
      {"no free place, not even the end", {{free_used, 0}}, kWhole},
      {"an end before the data", {{free + 8, 16}}, kWhole},
      {"an end past the file", {{free + 8, end + 512}}, kWhole},
      {"the end listed first",
       {{free, end},
        {free + 4, 0xFFFFFFFF - end},
        {free + 8, Get<uint32_t>(file, free)},
        {free + 12, Get<uint32_t>(file, free + 4)}},
       kWhole},
      {"a free place past the end", {{free, end + 100}}, kWhole},
      {"a free place in an entry", {{free, 4}}, kWhole},
      {"an empty entry past the end",
       {{next, 0x00030000}, {next + 10, end + 64}, {entry_used, entries + 1}},
       kWhole},
      {"a short achievement",
       {{next, 0x00010000}, {next + 14, 8}, {entry_used, entries + 1}},
       kPartlyWrong},
      {"a picture past the end", {{entry + 10, 0xFFFFFF00}}, kOneLost},
      {"a picture larger than the file", {{entry + 14, 0xFFFFFF00}}, kOneLost},
      {"a picture in another entry", {{entry + 10, 3000}}, kPartlyWrong},
  };
  for (const auto& test : cases) {
    CAPTURE(test.what);
    auto changed = file;
    for (const auto& [offset, value] : test.changes) {
      Set(changed, offset, value);
    }
    GpdInfoTitle gpd(kTitleId, changed);
    REQUIRE(gpd.IsValid() == (test.outcome != kNothing));
    if (test.outcome == kNothing) {
      continue;
    }
    REQUIRE(gpd.is_damaged() == (test.outcome != kWhole));
    // Also after the next saves.
    for (int save = 0; save < 3; ++save) {
      CAPTURE(save);
      REQUIRE(Holds(gpd, kSettingIds[0], 990, 1));
      REQUIRE(Holds(gpd, kSettingIds[1], 982, uint8_t(kSettingIds[1])));
      REQUIRE(Holds(gpd, kSettingIds[2], 982 + save, uint8_t(kSettingIds[2])));
      REQUIRE(gpd.GetImage(0x8000).size() ==
              (test.outcome == kOneLost ? 0 : 3000));
      const UserSetting setting =
          MakeSetting(kSettingIds[2], 983 + save, uint8_t(kSettingIds[2]));
      gpd.UpsertSetting(&setting);
      const auto saved = gpd.Serialize();
      gpd = GpdInfoTitle(kTitleId, saved);
      REQUIRE(gpd.IsValid());
      REQUIRE_FALSE(gpd.is_damaged());
      REQUIRE(gpd.Serialize() == saved);
    }
  }
}

TEST_CASE("Whatever a profile file holds, using it stays inside it", "[gpd]") {
  GpdInfoProfile dashboard;
  dashboard.AddNewTitle(kTitleId, u"A title", 20, 400);
  const std::vector<uint8_t> files[] = {MakeTitle().Serialize(),
                                        dashboard.Serialize()};
  std::mt19937 random(1);
  size_t used = 0;
  for (int i = 0; i < 20000; ++i) {
    CAPTURE(i);
    auto file = files[i & 1];
    // Mostly the header and the first entries, where the counts and places are.
    const size_t reach = random() % 4 ? 24 + 8 * 18 : file.size();
    for (int n = random() % 4 + 1; n; --n) {
      file[random() % reach] = uint8_t(random());
    }
    if (random() % 4 == 0) {
      file.resize(random() % file.size());
      file.shrink_to_fit();
    }
    GpdInfoTitle title(kTitleId, file);
    GpdInfoProfile profile(file);
    if (!title.IsValid()) {
      continue;
    }
    ++used;
    title.GetImage(0x8000);
    title.GetString(0x8000);
    title.GetTotalGamerscore();
    title.GetGamerscore();
    title.GetUnlockedAchievementCount();
    for (const auto* info : profile.GetTitlesInfo()) {
      profile.GetTitleName(info->title_id);
      if (auto* title_info = profile.GetTitleInfo(info->title_id)) {
        title_info->gamerscore_earned = 1;
      }
    }
    for (const uint32_t id : kSettingIds) {
      title.GetSetting(id);
      const UserSetting setting = MakeSetting(id, random() % 1000, 7);
      title.UpsertSetting(&setting);
    }
    const auto saved = title.Serialize();
    REQUIRE(GpdInfoTitle(kTitleId, saved).IsValid());
  }
  // Most damage above is to bytes that a file may hold.
  REQUIRE(used > 1000);
}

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
  console.profiles()->WaitForSaves();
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

TEST_CASE("The original of a damaged profile file is kept", "[gpd]") {
  const bool dashboard_damaged = GENERATE(false, true);
  const bool usable = GENERATE(false, true);
  CAPTURE(dashboard_damaged, usable);
  GpdInfoProfile listing;
  listing.AddNewTitle(kTitleId, u"A title");
  for (const uint32_t id : {kSettingIds[1], kSettingIds[2]}) {
    const UserSetting setting = MakeSetting(id, 982, 7);
    listing.UpsertSetting(&setting);
  }
  auto dashboard = listing.Serialize();
  auto title = MakeTitle().Serialize();
  auto& damaged = dashboard_damaged ? dashboard : title;
  // The last setting, or all of the data.
  damaged.resize(usable ? damaged.size() - 900 : 10000);
  Console console([&](const fs::path& folder) {
    REQUIRE(xe::filesystem::WriteAllBytes(folder / "FFFE07D1.gpd", dashboard));
    REQUIRE(xe::filesystem::WriteAllBytes(folder / "584111F7.gpd", title));
  });
  const auto kept = [&]() {
    size_t copies = 0;
    for (const auto& file : fs::directory_iterator(console.folder())) {
      copies += file.path().extension() == ".damaged" &&
                xe::filesystem::ReadAllBytes(file.path()) == damaged;
    }
    return copies;
  };
  REQUIRE(kept() == 1);
  // The game finds what was whole.
  const auto size = [&](uint32_t id) {
    auto* user = console.profiles()->GetProfile(uint8_t(0));
    const auto setting = console.tracker()->GetSetting(
        user, dashboard_damaged ? kDashboardID : kTitleId, id);
    return setting ? setting->get_extended_data().size() : 0;
  };
  REQUIRE(size(kSettingIds[1]) == (usable || !dashboard_damaged ? 982 : 0));
  // What it saves now is whole, and no second copy is made of it.
  console.Save(kSettingIds[0], 982, 1);
  GpdInfoProfile saved(xe::filesystem::ReadAllBytes(console.dashboard()));
  REQUIRE(saved.IsValid());
  REQUIRE_FALSE(saved.is_damaged());
  REQUIRE(Holds(saved, kSettingIds[0], 982, 1));
  console.profiles()->Logout(0);
  console.profiles()->Login(Console::kXuid, 0);
  REQUIRE(kept() == 1);
  REQUIRE(size(kSettingIds[1]) == (usable || !dashboard_damaged ? 982 : 0));
}

TEST_CASE("A profile file that can't be read is left alone", "[gpd]") {
#if XE_PLATFORM_WIN32
  WARN("needs a file without read permission");
#else
  const auto file = MakeTitle().Serialize();
  fs::path path;
  Console console([&](const fs::path& folder) {
    path = folder / "FFFE07D1.gpd";
    REQUIRE(xe::filesystem::WriteAllBytes(path, file));
    fs::permissions(path, fs::perms::none);
  });
  console.Save(kSettingIds[0], 982, 1);
  size_t files = 0;
  for (const auto& entry : fs::directory_iterator(console.folder())) {
    files += entry.path().filename().string().starts_with("FFFE07D1.gpd");
  }
  REQUIRE(files == 1);
  fs::permissions(path, fs::perms::owner_all);
  REQUIRE(xe::filesystem::ReadAllBytes(path) == file);
  // The next sign-in finds everything.
  console.profiles()->Logout(0);
  REQUIRE(xe::filesystem::ReadAllBytes(path) == file);
  console.profiles()->Login(Console::kXuid, 0);
  const auto setting = console.tracker()->GetSetting(
      console.profiles()->GetProfile(uint8_t(0)), kDashboardID, kSettingIds[0]);
  REQUIRE(setting);
  REQUIRE(setting->get_extended_data().size() == 982);
#endif
}

TEST_CASE("Threads that save at once each get saved", "[gpd]") {
  Console console;
  std::vector<std::thread> threads;
  for (uint8_t n = 0; n < 3; ++n) {
    threads.emplace_back([&, n]() {
      for (int i = 0; i < 300; ++i) {
        console.Save(kSettingIds[n], 982 - i % 7, n);
      }
      console.Save(kSettingIds[n], 982, n);
    });
  }
  for (auto& thread : threads) {
    thread.join();
  }
  GpdInfoProfile saved(xe::filesystem::ReadAllBytes(console.dashboard()));
  REQUIRE(saved.IsValid());
  for (uint8_t n = 0; n < 3; ++n) {
    REQUIRE(Holds(saved, kSettingIds[n], 982, n));
  }
}

TEST_CASE("The last save is written whatever comes next", "[gpd]") {
  auto spa_bytes = MakeSpa();
  SpaInfo spa(spa_bytes);
  spa.Load();
  Console console;
  const fs::path dashboard = console.dashboard();
  const fs::path title = console.folder() / "584111F7.gpd";
  const auto saved = [&](uint8_t fill) {
    GpdInfoProfile gpd(xe::filesystem::ReadAllBytes(dashboard));
    return Holds(gpd, kSettingIds[0], 982, fill);
  };
  for (uint8_t i = 0; i < 20; ++i) {
    CAPTURE(i);
    // The player removes a title just after it started.
    console.tracker()->UpdateSpaInfo(&spa);
    console.tracker()->UpdateSpaInfo(nullptr);
    console.tracker()->RemoveTitleFromPlayedList(Console::kXuid, kTitleId);
    REQUIRE_FALSE(fs::exists(title));
    // And signs out.
    console.Save(kSettingIds[0], 982, i);
    console.profiles()->Logout(0, false);
    REQUIRE(saved(i));
    REQUIRE_FALSE(fs::exists(title));
    console.profiles()->Login(Console::kXuid, 0, false);
  }
  // The app takes the kernel down.
  console.Save(kSettingIds[0], 982, 100);
  console.emulator.reset();
  REQUIRE(saved(100));
  for (const auto& file : fs::directory_iterator(dashboard.parent_path())) {
    CHECK(file.path().extension() != ".tmp");
  }
}

TEST_CASE("A profile can be looked at while another's files wait", "[gpd]") {
  Console console;
  {
    // As when the drive takes its time.
    const auto write_lock =
        console.profiles()->GetProfile(uint8_t(0))->FinishSaves();
    console.Save(kSettingIds[0], 982, 1);
    const auto start = std::chrono::steady_clock::now();
    console.profiles()->GetAccountIcon(Console::kXuid + 1);
    REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
  }
  console.profiles()->Logout(0, false);
  GpdInfoProfile saved(xe::filesystem::ReadAllBytes(console.dashboard()));
  REQUIRE(Holds(saved, kSettingIds[0], 982, 1));
}

TEST_CASE("The title data of an add-on is closed after it is read", "[gpd]") {
  Console console;
  const fs::path package = console.root / "content" / "0000000000000000" /
                           "584111F7" / "00000002" / "ADDON";
  fs::create_directories(package);
  REQUIRE(xe::filesystem::CreateEmptyFile(package / "spa.bin"));
  XCONTENT_AGGREGATE_DATA data = {};
  data.device_id = uint32_t(DummyDeviceId::HDD);
  data.content_type = XContentType::kMarketplaceContent;
  data.title_id = kTitleId;
  data.set_file_name("ADDON");
  uint32_t license = 0;
  auto* kernel_state = console.emulator->kernel_state();
  REQUIRE(kernel_state->xam_state()->content_manager()->OpenContent(
              "addon", 0, data, license) == X_ERROR_SUCCESS);
  const auto* entry =
      kernel_state->file_system()->ResolvePath("addon:\\spa.bin");
  REQUIRE(entry);
  REQUIRE_FALSE(entry->has_open_files());
}

// A DLL's entry point runs with the global critical region held.
TEST_CASE("A DLL can use a profile while it is saved", "[gpd]") {
  Console console;
  std::atomic<bool> stop = false;
  std::thread title([&]() {
    for (uint8_t i = 0; !stop; ++i) {
      console.Save(kSettingIds[0], 982, i);
    }
  });
  const auto* profile = console.profiles()->GetProfile(uint8_t(0));
  bool stuck = false;
  for (int i = 0; i < 2000 && !stuck; ++i) {
    std::this_thread::sleep_for(std::chrono::microseconds(50));
    std::future<void> use;
    const auto global_lock = xe::global_critical_region::AcquireDirect();
    // Long enough for a save to have begun.
    std::this_thread::sleep_for(std::chrono::microseconds(300));
    use = std::async(std::launch::async,
                     [&]() { profile->GetTitleAchievementStats(kTitleId); });
    stuck = use.wait_for(std::chrono::seconds(5)) != std::future_status::ready;
  }
  stop = true;
  title.join();
  REQUIRE_FALSE(stuck);
}

// The app replaces a signed-in profile's files and then signs it out and in.
TEST_CASE("An imported profile file isn't replaced at sign-out", "[gpd]") {
  // Mounted once, so that signing in again lists the folder anew.
  Console console([](const fs::path&) {});
  console.Save(kSettingIds[0], 982, 1);
  const fs::path path = console.dashboard();
  GpdInfoProfile imported;
  const UserSetting setting = MakeSetting(kSettingIds[0], 500, 2);
  imported.UpsertSetting(&setting);
  REQUIRE(xe::filesystem::WriteAllBytes(path, imported.Serialize()));
  console.profiles()->Logout(0, false);
  REQUIRE(xe::filesystem::ReadAllBytes(path) == imported.Serialize());
  console.profiles()->Login(Console::kXuid, 0, false);
  const auto read = console.tracker()->GetSetting(
      console.profiles()->GetProfile(uint8_t(0)), kDashboardID, kSettingIds[0]);
  REQUIRE(read);
  REQUIRE(read->get_extended_data().size() == 500);
}

TEST_CASE("A title's file is used when the list doesn't name it", "[gpd]") {
  auto spa_bytes = MakeSpa();
  SpaInfo spa(spa_bytes);
  spa.Load();
  auto title = MakeTitle();
  for (const auto* entry : spa.GetAchievements()) {
    const AchievementDetails details(entry, &spa, XLanguage::kEnglish);
    title.AddAchievement(&details);
  }
  auto* achievement = title.GetAchievementEntry(1);
  REQUIRE(achievement);
  achievement->flags =
      achievement->flags | static_cast<uint32_t>(AchievementFlags::kAchieved);
  // Another title that is still listed, with or without the totals.
  const int32_t totals = GENERATE(0, 5, 50);
  CAPTURE(totals);
  GpdInfoProfile listing;
  listing.AddNewTitle(0x4D530001, u"Another title", 3, 40);
  listing.GetTitleInfo(0x4D530001)->gamerscore_earned = 5;
  listing.GetTitleInfo(0x4D530001)->achievements_unlocked = 5;
  if (totals) {
    for (const auto id :
         {UserSettingId::XPROFILE_GAMERCARD_CRED,
          UserSettingId::XPROFILE_GAMERCARD_ACHIEVEMENTS_EARNED}) {
      const UserSetting setting(id, totals);
      listing.UpsertSetting(&setting);
    }
  }
  Console console([&](const fs::path& folder) {
    REQUIRE(xe::filesystem::WriteAllBytes(folder / "FFFE07D1.gpd",
                                          listing.Serialize()));
    REQUIRE(xe::filesystem::WriteAllBytes(folder / "584111F7.gpd",
                                          title.Serialize()));
  });
  console.tracker()->UpdateSpaInfo(&spa);

  GpdInfoTitle saved(kTitleId, xe::filesystem::ReadAllBytes(console.folder() /
                                                            "584111F7.gpd"));
  REQUIRE(saved.IsValid());
  REQUIRE(Holds(saved, kSettingIds[0], 982, uint8_t(kSettingIds[0])));
  REQUIRE(saved.GetUnlockedAchievementCount() == 1);
  const auto info =
      console.tracker()->GetUserTitleInfo(Console::kXuid, kTitleId);
  REQUIRE(info);
  CHECK(info->achievements_count == 2);
  CHECK(info->unlocked_achievements_count == 1);
  CHECK(info->gamerscore_amount == 30);
  CHECK(info->title_earned_gamerscore == 10);

  // The profile's totals have it too, and lose it with the title.
  const auto total = [&](UserSettingId id) {
    const auto setting = console.tracker()->GetSetting(
        console.profiles()->GetProfile(uint8_t(0)), kDashboardID, uint32_t(id));
    return setting ? std::get<int32_t>(setting->get_host_data()) : -1;
  };
  CHECK(total(UserSettingId::XPROFILE_GAMERCARD_CRED) == std::max(totals, 15));
  CHECK(total(UserSettingId::XPROFILE_GAMERCARD_ACHIEVEMENTS_EARNED) ==
        std::max(totals, 6));
  console.tracker()->UpdateSpaInfo(nullptr);
  console.tracker()->RemoveTitleFromPlayedList(Console::kXuid, kTitleId);
  CHECK(total(UserSettingId::XPROFILE_GAMERCARD_CRED) ==
        std::max(totals, 15) - 10);
  CHECK(total(UserSettingId::XPROFILE_GAMERCARD_ACHIEVEMENTS_EARNED) ==
        std::max(totals, 6) - 1);
}

// A package can bring newer title data while the title runs.
TEST_CASE("Title data can be replaced while it is in use", "[gpd]") {
  Console console;
  auto* xam_state = console.emulator->kernel_state()->xam_state();
  const auto load = [&](uint16_t version) {
    auto bytes = MakeSpa();
    // After the header's section header, the title's id and type.
    const size_t header = bytes.size() - sizeof(TitleHeaderData);
    REQUIRE(Get<uint32_t>(bytes, header) == kTitleId);
    Set(bytes, header + 8, version);
    const SpaInfo spa(bytes);
    xam_state->LoadSpaInfo(&spa);
  };
  load(1);
  std::atomic<bool> stop = false;
  std::vector<std::thread> threads;
  for (uint32_t id = 1; id <= 2; ++id) {
    threads.emplace_back([&, id]() {
      while (!stop) {
        xam_state->user_tracker()->UnlockAchievement(Console::kXuid, id);
        // As the achievement's message box does.
        const auto* achievement = xam_state->spa_info()->GetAchievement(id);
        if (!achievement || achievement->id != id) {
          stop = true;
        }
      }
    });
  }
  for (uint16_t version = 2; version < 300 && !stop; ++version) {
    load(version);
  }
  const bool wrong = stop.exchange(true);
  for (auto& thread : threads) {
    thread.join();
  }
  REQUIRE_FALSE(wrong);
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

TEST_CASE("A profile set for two slots is signed in to the first", "[gpd]") {
  Console console;
  cvars::logged_profile_slot_1_xuid = cvars::logged_profile_slot_0_xuid;
  console.Start();
  const auto* profiles = console.profiles();
  REQUIRE(profiles->GetProfile(uint8_t(0)));
  REQUIRE(profiles->GetProfile(uint8_t(0))->xuid() == Console::kXuid);
  REQUIRE_FALSE(profiles->GetProfile(uint8_t(1)));
  REQUIRE(cvars::logged_profile_slot_1_xuid == "0000000000000000");

  // Moving it is as before.
  console.profiles()->Login(Console::kXuid, 1);
  console.Start();
  REQUIRE_FALSE(console.profiles()->GetProfile(uint8_t(0)));
  REQUIRE(console.profiles()->GetProfile(uint8_t(1)));
}

}  // namespace xe::kernel::test
