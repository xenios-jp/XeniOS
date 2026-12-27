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
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <future>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "xenia/apu/audio_media_player.h"
#include "xenia/apu/audio_system.h"
#include "xenia/apu/nop_audio_driver.h"
#include "xenia/base/mutex.h"
#include "xenia/base/string.h"
#include "xenia/emulator.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/xam/apps/xmp_app.h"
#include "xenia/kernel/xnotifylistener.h"
#include "xenia/vfs/device.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/file.h"
#include "xenia/vfs/virtual_file_system.h"

#include "third_party/catch/include/catch.hpp"

namespace xe::kernel::test {

using namespace std::chrono_literals;
using apu::AudioMediaPlayer;
using xam::apps::XmpApp;

namespace {

constexpr auto kTimeLimit = 5s;

bool WaitUntil(auto&& condition, std::chrono::milliseconds limit = kTimeLimit) {
  const auto end = std::chrono::steady_clock::now() + limit;
  while (!condition()) {
    if (std::chrono::steady_clock::now() > end) {
      return false;
    }
    std::this_thread::sleep_for(1ms);
  }
  return true;
}

// 24 ms each of silence at 128 kbit/s and 48 kHz.
std::vector<uint8_t> MakeMp3(size_t frames) {
  constexpr size_t kFrameSize = 384;
  std::vector<uint8_t> song(frames * kFrameSize);
  for (size_t i = 0; i < song.size(); i += kFrameSize) {
    song[i] = 0xFF;
    song[i + 1] = 0xFB;
    song[i + 2] = 0x94;
  }
  return song;
}

// The songs on a drive that can be held up in the middle of a read.
class SongDevice : public vfs::Device {
 public:
  explicit SongDevice(const std::string_view mount_path)
      : Device(mount_path), root_(this, nullptr, "", 0) {
    root_.MakeFolder();
  }

  void Add(const std::string& name, size_t frames) {
    root_.Add(std::make_unique<SongEntry>(this, &root_, name, frames));
  }

  void Hold() {
    std::lock_guard<std::mutex> lock(mutex_);
    held_ = true;
  }
  void Release() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      held_ = false;
    }
    released_.notify_all();
  }
  // How often a read of |name| has started.
  size_t Reads(const std::string& name) {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::ranges::count(reads_, name);
  }

  bool Initialize() override { return true; }
  void Dump(StringBuffer* string_buffer) override {}
  vfs::Entry* ResolvePath(const std::string_view path) override {
    return root_.ResolvePath(path);
  }
  const std::string& name() const override { return name_; }
  uint32_t attributes() const override { return 0; }
  uint32_t component_name_max_length() const override { return 40; }
  uint32_t total_allocation_units() const override { return 1; }
  uint32_t available_allocation_units() const override { return 0; }
  uint32_t sectors_per_allocation_unit() const override { return 1; }
  uint32_t bytes_per_sector() const override { return 0x200; }

 private:
  class SongEntry : public vfs::Entry {
   public:
    SongEntry(SongDevice* device, Entry* parent, const std::string_view name,
              size_t frames)
        : Entry(device, parent, name), song_(MakeMp3(frames)) {
      attributes_ = vfs::kFileAttributeNormal;
      size_ = song_.size();
    }
    void MakeFolder() { attributes_ = vfs::kFileAttributeDirectory; }
    void Add(std::unique_ptr<Entry> entry) {
      children_.push_back(std::move(entry));
    }
    std::span<const uint8_t> song() const { return song_; }
    X_STATUS Open(uint32_t desired_access, vfs::File** out_file) override {
      *out_file = new SongFile(desired_access, this);
      return X_STATUS_SUCCESS;
    }

   private:
    bool DeleteEntryInternal(Entry* entry) override { return false; }
    std::vector<uint8_t> song_;
  };

  class SongFile : public vfs::File {
   public:
    using File::File;
    void Destroy() override { delete this; }
    X_STATUS ReadSync(std::span<uint8_t> buffer, size_t byte_offset,
                      size_t* out_bytes_read) override {
      static_cast<SongDevice*>(entry()->device())->OnRead(entry()->name());
      const auto song = static_cast<SongEntry*>(entry())->song();
      std::ranges::copy(song.subspan(byte_offset, buffer.size()),
                        buffer.begin());
      *out_bytes_read = buffer.size();
      return X_STATUS_SUCCESS;
    }
    X_STATUS WriteSync(std::span<const uint8_t> buffer, size_t byte_offset,
                       size_t* out_bytes_written) override {
      return X_STATUS_ACCESS_DENIED;
    }
  };

  void OnRead(const std::string& name) {
    std::unique_lock<std::mutex> lock(mutex_);
    reads_.push_back(name);
    released_.wait(lock, [this] { return !held_; });
  }

  std::string name_ = "SongDevice";
  SongEntry root_;
  std::mutex mutex_;
  std::condition_variable released_;
  bool held_ = false;
  std::vector<std::string> reads_;
};

class SilentAudioSystem : public apu::AudioSystem {
 public:
  explicit SilentAudioSystem(cpu::Processor* processor)
      : AudioSystem(processor) {}
  std::string name() const override { return "silent"; }
  apu::AudioDriver* CreateDriver(threading::Semaphore* semaphore,
                                 uint32_t frequency, uint32_t channels,
                                 bool need_format_conversion) override {
    return nullptr;
  }

 protected:
  X_STATUS CreateDriver(size_t index, threading::Semaphore* semaphore,
                        apu::AudioDriver** out_driver) override {
    *out_driver = new apu::nop::NopAudioDriver(semaphore);
    return X_STATUS_SUCCESS;
  }
};

// An emulator with two songs of 24 s, "a" and "b", and one of 480 ms, "short".
struct Player {
  Player() {
    std::random_device rd;
    root = std::filesystem::temp_directory_path() /
           ("xenia-xmp-player-test-" + std::to_string(rd()));
    std::filesystem::create_directories(root);
    emulator = std::make_unique<Emulator>("", root, root, root);
    REQUIRE(emulator->Setup(
                nullptr, nullptr, true,
                [](cpu::Processor* processor) {
                  return std::make_unique<SilentAudioSystem>(processor);
                },
                nullptr, nullptr) == X_STATUS_SUCCESS);
    REQUIRE(emulator->SetupSubsystems() == X_STATUS_SUCCESS);
    auto device = std::make_unique<SongDevice>("\\Device\\Songs");
    songs = device.get();
    songs->Add("a", 1000);
    songs->Add("b", 1000);
    songs->Add("short", 20);
    REQUIRE(emulator->file_system()->RegisterDevice(std::move(device)));
  }
  ~Player() {
    if (emulator->file_system()) {
      songs->Release();
    }
    emulator.reset();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  }

  AudioMediaPlayer* operator->() { return emulator->audio_media_player(); }

  // Songs have the handles 1, 2 and so on.
  void AddPlaylist(uint32_t handle, std::initializer_list<const char*> names) {
    AddPlaylist(emulator->audio_media_player(), handle, names);
  }
  void AddPlaylist(AudioMediaPlayer* media_player, uint32_t handle,
                   std::initializer_list<const char*> names) {
    auto playlist = std::make_unique<XmpApp::Playlist>();
    playlist->handle = handle;
    for (const char* name : names) {
      auto song = std::make_unique<XmpApp::Song>();
      song->handle = ++last_song;
      song->file_path = u"\\Device\\Songs\\" + xe::to_utf16(name);
      playlist->songs.push_back(std::move(song));
    }
    media_player->AddPlaylist(handle, std::move(playlist));
  }

  // Leaves the worker in the middle of loading the playlist's first song.
  void StartLoading(uint32_t playlist, const std::string& name) {
    songs->Hold();
    REQUIRE((*this)->Play(playlist, 0, false) == X_STATUS_SUCCESS);
    REQUIRE(WaitUntil([&] { return songs->Reads(name) == 1; }));
  }

  std::filesystem::path root;
  std::unique_ptr<Emulator> emulator;
  SongDevice* songs = nullptr;
  uint32_t last_song = 0;
};

}  // namespace

TEST_CASE("A title can be stopped while its song loads", "[xmp]") {
  Player player;
  player.AddPlaylist(1, {"a"});
  player.StartLoading(1, "a");

  AudioMediaPlayer* media_player = player.emulator->audio_media_player();
  std::atomic<bool> done = false;
  std::thread stop([&] {
    player.emulator->Shutdown();
    done = true;
  });
  // The song arrives once the player waits for its worker.
  std::this_thread::sleep_for(200ms);
  player.songs->Release();
  const bool stopped = WaitUntil([&] { return done.load(); });
  if (!stopped) {
    // Lets a player that hangs go, so that the test ends.
    media_player->Stop();
  }
  stop.join();
  REQUIRE(stopped);
}

TEST_CASE("A song stopped while it loads doesn't play", "[xmp]") {
  Player player;
  player.AddPlaylist(1, {"a"});
  player.StartLoading(1, "a");

  SECTION("by a stop") { player->Stop(true, false); }
  SECTION("with its playlist deleted") { REQUIRE(player->RemovePlaylist(1)); }
  player.songs->Release();
  CHECK_FALSE(WaitUntil([&] { return !player->IsIdle(); }, 300ms));
  CHECK_FALSE(player->GetCurrentSong());

  // The next one does.
  player.AddPlaylist(2, {"b"});
  REQUIRE(player->Play(2, 0, false) == X_STATUS_SUCCESS);
  CHECK(WaitUntil([&] { return player->IsPlaying(); }));
  CHECK(player.songs->Reads("b") == 1);
}

TEST_CASE("Another song replaces one that loads", "[xmp]") {
  Player player;
  player.AddPlaylist(1, {"a", "b"});
  player.StartLoading(1, "a");

  SECTION("by its handle") {
    REQUIRE(player->Play(1, 2, false) == X_STATUS_SUCCESS);
  }
  SECTION("as the next one") { REQUIRE(player->Next() == X_STATUS_SUCCESS); }
  SECTION("as the previous one") {
    REQUIRE(player->Previous() == X_STATUS_SUCCESS);
  }
  player.songs->Release();
  CHECK(WaitUntil([&] { return player->IsPlaying(); }));
  CHECK(player.songs->Reads("b") == 1);
  REQUIRE(player->GetCurrentSong());
  CHECK(player->GetCurrentSong()->handle == 2);
}

TEST_CASE("Deleting another playlist leaves the song alone", "[xmp]") {
  Player player;
  player.AddPlaylist(1, {"a"});
  player.AddPlaylist(2, {"b"});
  REQUIRE(player->Play(1, 0, false) == X_STATUS_SUCCESS);
  REQUIRE(WaitUntil([&] { return player->IsPlaying(); }));

  SECTION("while it plays") {
    CHECK_FALSE(player->RemovePlaylist(2));
    CHECK(player->IsPlaying());
  }
  SECTION("while it loads") {
    player.StartLoading(2, "b");
    CHECK_FALSE(player->RemovePlaylist(1));
    player.songs->Release();
    CHECK(WaitUntil([&] { return player->IsPlaying(); }));
  }
}

TEST_CASE("A song set right after a stop doesn't hide the stop", "[xmp]") {
  Player player;
  for (uint32_t i = 1; i <= 100; ++i) {
    player.AddPlaylist(i, {i % 2 ? "a" : "b"});
    REQUIRE(player->Play(i, 0, false) == X_STATUS_SUCCESS);
    REQUIRE(WaitUntil([&] { return player->IsPlaying(); }));
    REQUIRE(player.songs->Reads(i % 2 ? "a" : "b") == (i + 1) / 2);
    REQUIRE(player->RemovePlaylist(i));
  }
}

TEST_CASE("A song set as another ends plays next", "[xmp]") {
  Player player;
  player.AddPlaylist(1, {"short", "a", "b"});
  REQUIRE(player->Play(1, 0, false) == X_STATUS_SUCCESS);
  REQUIRE(WaitUntil([&] { return player->IsPlaying(); }));
  std::this_thread::sleep_for(100ms);
  {
    // Holds the player up where it tells the title of the end.
    auto global_lock = global_critical_region::AcquireDirect();
    REQUIRE(WaitUntil([&] { return player->IsIdle(); }));
    REQUIRE(player->Play(1, 3, false) == X_STATUS_SUCCESS);
  }
  CHECK(WaitUntil([&] { return player.songs->Reads("b") == 1; }));
  CHECK(player.songs->Reads("a") == 0);
}

TEST_CASE("The player ends at once in every state", "[xmp]") {
  Player player;
  // Ends |media_player| and returns how long that took. One that hangs is left
  // behind, so that the test ends.
  const auto end = [](std::unique_ptr<AudioMediaPlayer> media_player) {
    const auto start = std::chrono::steady_clock::now();
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread([done, media_player = media_player.release()] {
      delete media_player;
      *done = true;
    }).detach();
    return WaitUntil([&] { return done->load(); })
               ? std::chrono::steady_clock::now() - start
               : std::chrono::steady_clock::duration::max();
  };
  enum class When {
    kStarted,
    kWaiting,
    kPlaying,
    kPaused,
    kBetweenSongs,
    kAfterItsPlaylist
  };
  const When when =
      GENERATE(When::kStarted, When::kWaiting, When::kPlaying, When::kPaused,
               When::kBetweenSongs, When::kAfterItsPlaylist);
  CAPTURE(int(when));
  auto listener = object_ref<XNotifyListener>(
      new XNotifyListener(player.emulator->kernel_state()));
  listener->Initialize(~uint64_t(0), 0, ~uint32_t(0));
  // The best of a few, as a busy host delays some.
  auto best = std::chrono::steady_clock::duration::max();
  for (int round = 0; round < 5; ++round) {
    auto media_player = std::make_unique<AudioMediaPlayer>(
        player.emulator->audio_system(), player.emulator->kernel_state(),
        nullptr);
    media_player->Setup();
    if (when == When::kWaiting) {
      std::this_thread::sleep_for(50ms);
    } else if (when != When::kStarted) {
      player.AddPlaylist(media_player.get(), 1, {"short", "a"});
      REQUIRE(media_player->Play(1, 0, false) == X_STATUS_SUCCESS);
      REQUIRE(WaitUntil([&] { return media_player->IsPlaying(); }));
    }
    auto took = std::chrono::steady_clock::duration::max();
    if (when == When::kBetweenSongs) {
      // It has told the title of the start, which takes the lock as well.
      REQUIRE(WaitUntil([&] {
        uint32_t loaded = 0;
        return listener->DequeueNotification(kXNotificationXmpStateChanged,
                                             &loaded) &&
               loaded;
      }));
      {
        // Holds the player up where it tells the title of the end.
        auto global_lock = global_critical_region::AcquireDirect();
        REQUIRE(WaitUntil([&] { return media_player->IsIdle(); }));
        AudioMediaPlayer* const ending = media_player.release();
        std::promise<void> started;
        auto result = std::async(std::launch::async, [&] {
          started.set_value();
          return end(std::unique_ptr<AudioMediaPlayer>(ending));
        });
        started.get_future().wait();
        std::this_thread::sleep_for(20ms);
        global_lock.unlock();
        took = result.get();
      }
    } else {
      if (when == When::kPaused) {
        media_player->Pause();
        REQUIRE(media_player->IsPaused());
      } else if (when == When::kAfterItsPlaylist) {
        REQUIRE(media_player->RemovePlaylist(1));
      }
      took = end(std::move(media_player));
    }
    REQUIRE(took != std::chrono::steady_clock::duration::max());
    best = std::min(best, took);
  }
  CHECK(best < 250ms);
}

}  // namespace xe::kernel::test
