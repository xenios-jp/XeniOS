/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2025 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import <Foundation/Foundation.h>
#import <GameController/GameController.h>

#include <pthread.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"

#include "xenia/app/copy_patch_store.h"
#include "xenia/base/cvar.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/string.h"
#include "xenia/base/threading.h"
#include "xenia/base/xxhash.h"
#include "xenia/config.h"
#include "xenia/cpu/backend/code_cache.h"
#include "xenia/cpu/backend/jit_memory_ios.h"
#include "xenia/cpu/processor.h"
#include "xenia/emulator.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/trace_writer.h"
#include "xenia/ui/ios/app/ios_lifecycle_audio_session.h"
#include "xenia/ui/ios/app/ios_main_view_controller.h"
#include "xenia/ui/ios/app/ios_picture.h"
#include "xenia/ui/ios/app/ios_window_layout.h"
#include "xenia/ui/ios/app/windowed_app_context_ios.h"
#include "xenia/ui/ios/game/ios_launch_status.h"
#include "xenia/ui/ios/game/ios_shader_compile_indicator.h"
#include "xenia/ui/ios/game/window_ios.h"
#include "xenia/ui/ios/gpu_lab/gpu_lab_ios.h"
#include "xenia/ui/ios/launcher/ios_dashboard.h"
#include "xenia/ui/ios/launcher/ios_game_library_store.h"
#include "xenia/ui/ios/settings/ios_config_catalog.h"
#include "xenia/ui/ios/settings/ios_config_storage.h"
#include "xenia/ui/ios/shared/ios_crash_reporting.h"
#include "xenia/ui/ios/shared/ios_diagnostics.h"
#include "xenia/ui/ios/shared/ios_diagnostics_outbox.h"
#include "xenia/ui/ios/shared/ios_host_capabilities.h"
#include "xenia/ui/ios/shared/ios_idle_timer.h"
#include "xenia/ui/ios/shared/ios_live_social_bridge.h"
#include "xenia/ui/ios/shared/ios_microphone.h"
#include "xenia/ui/ios/shared/ios_online_features.h"
#include "xenia/ui/ios/shared/ios_party_voice.h"
#include "xenia/ui/ios/shared/ios_profile_data.h"
#include "xenia/ui/ios/shared/ios_session_cpu.h"
#include "xenia/ui/ios/shared/ios_session_stats.h"
#include "xenia/ui/ios/shared/ios_system_utils.h"
#include "xenia/ui/ios/shared/ios_theme_controls.h"
#include "xenia/ui/metal/metal_presenter.h"
#include "xenia/ui/presenter.h"
#include "xenia/ui/window.h"
#include "xenia/ui/windowed_app.h"

// Graphics system.
#include "xenia/gpu/metal/metal_compile_activity.h"
#include "xenia/gpu/metal/metal_graphics_system.h"
#if defined(XE_IOS_MOLTENVK_ENABLED)
#include "xenia/gpu/vulkan/vulkan_graphics_system.h"
#endif

// Audio systems.
#include "xenia/apu/nop/nop_audio_system.h"
#include "xenia/apu/phase/phase_audio_system.h"
#include "xenia/apu/sdl/sdl_audio_system.h"
#include "xenia/apu/voice/apple/apple_voice_codec.h"
#include "xenia/apu/voice/apple/apple_voice_device.h"

// Input drivers.
#include "xenia/hid/input_system.h"
#include "xenia/hid/keyboard/keyboard_hid.h"
#include "xenia/hid/nop/nop_hid.h"
#include "xenia/hid/sdl/sdl_hid.h"
#include "xenia/hid/touch/touch_hid_ios.h"
#include "xenia/kernel/guest_scheduler.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/util/object_table.h"
#include "xenia/kernel/xam/achievement_manager.h"
#include "xenia/kernel/xam/gamer_pictures.h"
#include "xenia/kernel/xam/user_tracker.h"
#include "xenia/kernel/xam/xam.h"
#include "xenia/kernel/xam/xam_module.h"
#include "xenia/kernel/xam/xam_state.h"
#include "xenia/kernel/xthread.h"
#include "xenia/patcher/patch_db.h"
#include "xenia/patcher/patcher.h"

DECLARE_string(screen_fill_detail);
DECLARE_bool(present_letterbox);
DECLARE_bool(metal_presenter_use_metalfx);

// CVars normally defined in xenia_main.cc (excluded on iOS).
DEFINE_path(storage_root, "",
            "Root path for persistent internal data storage (config, etc.), or empty "
            "to use the path preferred for the OS.",
            "Storage");
DEFINE_transient_bool(portable, false, "Specifies if Xenia should run in portable mode.",
                      "General");
DEFINE_path(content_root, "",
            "Root path for guest content storage (saves, etc.), or empty to use the "
            "content folder under the storage root.",
            "Storage");
DEFINE_path(cache_root, "",
            "Root path for cache files. If empty, the cache folder under the storage "
            "root will be used.",
            "Storage");
DECLARE_string(apu);
DECLARE_string(gpu);
DECLARE_string(systemlink_transport);
DEFINE_bool(ios_emulator_thread_user_initiated_qos, false,
            "Run the iOS emulator host thread at user-initiated QoS. This is an "
            "iOS scheduler experiment for devices where guest CPU work falls behind.",
            "iOS");

// CVar normally defined in windowed_app_main_qt.cc (excluded on iOS).
DEFINE_transient_path(target, "", "Specifies the target file to run.", "General");
DECLARE_string(launch_module);
DECLARE_uint32(launch_flags);
DECLARE_string(launch_data);

DECLARE_string(cpu);
DECLARE_uint32(kernel_build_version);

namespace xe {
namespace app {

namespace {

std::filesystem::path IOSPatchesDirectory(const std::filesystem::path& storage_root) {
  return storage_root / patcher::kPatchesFolderName;
}

std::string DisplayNameForPatchFile(const patcher::PatchSourceFile& bundled) {
  return patcher::PatchDisplayName(bundled);
}

// The patch checks of the library's copies (app::CopyPatchStore): one store, kept with the
// caches; a page that opens checks its copy at once, and after a scan every copy is checked one at
// a time at low priority, paused while a game runs, a scan reads the library or the app is in the
// background, and stopped when the app quits.
struct IOSCopyPatchChecks {
  std::unique_ptr<app::CopyPatchStore> store;
  // The patch files' folder and the profile-less content folder updates are installed in, as
  // they are when a check starts.
  std::function<std::pair<std::filesystem::path, std::filesystem::path>()> folders;
  std::function<bool()> game_running;
  dispatch_queue_t pass_queue = nullptr;
  std::atomic<int> scans{0};
  std::atomic<bool> stopping{false};
  std::atomic<uint64_t> pass{0};
  std::mutex mutex;
  std::set<std::string> page_checks;  // mutex

  bool Paused() const {
    return xe_ios_app_in_background() || scans.load() > 0 || (game_running && game_running());
  }

  // One copy, on the calling thread.
  app::CopyPatchCheck Check(const std::string& copy, bool* changed) {
    const auto [patches_dir, content_root] = folders();
    patcher::Patcher patcher(patches_dir);
    bool ran = false;
    const auto start = std::chrono::steady_clock::now();
    // The Metal backend gives a title the extended EDRAM it asks for.
    auto check = app::CheckCopyThroughStore(
        *store, patcher, std::filesystem::path(copy), content_root,
        [](bool needed) { return needed; }, &ran, changed);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count();
    // The version, never the path.
    XELOGI("Patch check: {:08X} {:016X} {} in {} ms ({})", check.title_id, check.module_hash,
           app::CopyCheckFailureName(check.failure), ms,
           !ran                    ? "kept"
           : (changed && *changed) ? "checked, changed"
                                   : "checked");
    return check;
  }
};

std::filesystem::path PatchStatePath(const std::filesystem::path& storage_root, uint32_t title_id) {
  char filename[16];
  std::snprintf(filename, sizeof(filename), "%08X.json", title_id);
  return storage_root / "patch_states" / filename;
}

void SavePatchStates(const std::filesystem::path& storage_root,
                     const std::vector<patcher::PatchApplyState>& states) {
  std::map<uint32_t, std::vector<const patcher::PatchApplyState*>> by_title;
  for (const auto& state : states) {
    by_title[state.title_id].push_back(&state);
  }
  for (const auto& [title_id, title_states] : by_title) {
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("build_hash");
    writer.Uint64(title_states.empty() ? 0 : title_states.front()->module_hash);
    writer.Key("patches");
    writer.StartArray();
    for (const auto* state : title_states) {
      writer.StartObject();
      writer.Key("file");
      writer.String(state->file.c_str());
      writer.Key("patch");
      writer.String(state->patch_name.c_str());
      writer.Key("status");
      switch (state->status) {
        case patcher::PatchStatus::kOff:
          writer.String("off");
          break;
        case patcher::PatchStatus::kApplied:
          writer.String("applied");
          break;
        case patcher::PatchStatus::kNeedsUpdate:
          writer.String("needs_update");
          break;
      }
      writer.Key("reason");
      writer.String(state->reason.c_str());
      writer.Key("class");
      writer.String(std::string(patcher::PatchFailureName(state->failure)).c_str());
      writer.Key("wanted");
      writer.Bool(state->wanted);
      writer.Key("build");
      writer.String(state->build.c_str());
      writer.EndObject();
    }
    writer.EndArray();
    writer.EndObject();
    const auto path = PatchStatePath(storage_root, title_id);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      continue;
    }
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (output) {
      output.write(buffer.GetString(), static_cast<std::streamsize>(buffer.GetSize()));
    }
  }
  // This record is created only after the user opted in. It contains no reason
  // text or patch file names.
  if (!xe_ios_online_features_enabled() || !xe_ios_share_diagnostics_enabled()) {
    return;
  }
  NSMutableArray* unavailable = [NSMutableArray array];
  for (const auto& state : states) {
    if (state.status != patcher::PatchStatus::kNeedsUpdate || !state.wanted) {
      continue;
    }
    [unavailable addObject:@{
      @"patch" : [NSString stringWithUTF8String:state.patch_name.c_str()],
      @"moduleHash" : [NSString
          stringWithFormat:@"%016llX", static_cast<unsigned long long>(state.module_hash)],
      @"build" : [NSString stringWithUTF8String:state.build.c_str()],
      @"reasonClass" : [NSString
          stringWithUTF8String:std::string(patcher::PatchFailureName(state.failure)).c_str()]
    }];
  }
  if (unavailable.count) {
    xe_ios_diagnostics_enqueue(
        @"patches",
        @{@"patches" : unavailable,
          @"cpuBackend" : @(ui::CurrentSessionCPUName())});
  }
}

std::vector<patcher::PatchApplyState> LoadPatchStates(const std::filesystem::path& storage_root,
                                                      uint32_t title_id) {
  std::ifstream input(PatchStatePath(storage_root, title_id), std::ios::binary);
  if (!input) {
    return {};
  }
  std::string json((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  rapidjson::Document document;
  document.Parse(json.data(), json.size());
  if (!document.IsObject() || !document.HasMember("patches") || !document["patches"].IsArray()) {
    return {};
  }
  std::vector<patcher::PatchApplyState> states;
  const uint64_t module_hash = document.HasMember("build_hash") && document["build_hash"].IsUint64()
                                   ? document["build_hash"].GetUint64()
                                   : 0;
  for (const auto& item : document["patches"].GetArray()) {
    if (!item.IsObject()) {
      continue;
    }
    patcher::PatchApplyState state;
    state.title_id = title_id;
    state.module_hash = module_hash;
    auto get_string = [&](const char* key, std::string* value) {
      if (item.HasMember(key) && item[key].IsString()) {
        *value = item[key].GetString();
      }
    };
    get_string("file", &state.file);
    get_string("patch", &state.patch_name);
    get_string("reason", &state.reason);
    std::string failure;
    get_string("class", &failure);
    state.failure = patcher::PatchFailureFromName(failure);
    get_string("build", &state.build);
    state.wanted = item.HasMember("wanted") && item["wanted"].IsBool() && item["wanted"].GetBool();
    if (item.HasMember("status") && item["status"].IsString()) {
      const std::string_view status(item["status"].GetString(), item["status"].GetStringLength());
      if (status == "applied") {
        state.status = patcher::PatchStatus::kApplied;
      } else if (status == "needs_update") {
        state.status = patcher::PatchStatus::kNeedsUpdate;
      }
    }
    states.push_back(std::move(state));
  }
  return states;
}

// The Documents patches folder, where Files shows the user's own patch files, in the bundle's
// layout (<game>/<game>.patch.toml), and switches.toml, the user's switches. A file there is used
// whole in place of the bundled file of the same name; files an earlier version saved under other
// names stay where they are, unread (patcher::EnumeratePatchesForTitle). The Mac app's storage is
// shared with Xenia Edge, so there it uses a folder of its own (patcher::kPatchesFolderName) and
// leaves Edge's patches folder alone.
void PrepareIOSPatchesDirectory(const std::filesystem::path& storage_root) {
  std::error_code ec;
  std::filesystem::create_directories(IOSPatchesDirectory(storage_root), ec);
  if (ec) {
    XELOGW("iOS patches: failed creating the Documents patches folder: {}", ec.message());
  }
}

std::vector<patcher::PatchSourceFile> EnumerateIOSPatchFilesForTitle(
    const std::filesystem::path& storage_root, uint32_t title_id,
    ui::IOSPatchDiscoverySummary* summary_out = nullptr) {
  const std::filesystem::path patches_dir = IOSPatchesDirectory(storage_root);
  std::vector<patcher::PatchSourceFile> patch_files =
      patcher::EnumeratePatchesForTitle(title_id ? patches_dir : std::filesystem::path(), title_id);
  if (summary_out) {
    std::error_code ec;
    summary_out->directory_path = xe::path_to_utf8(patches_dir.lexically_normal());
    summary_out->directory_exists = std::filesystem::is_directory(patches_dir, ec);
    summary_out->bundled_files = patcher::EnumeratePatchesForTitle({}, title_id).size();
    summary_out->files = patch_files.size();
  }
  return patch_files;
}

ui::IOSPatchFileSummary BuildIOSPatchFileSummary(const patcher::PatchSourceFile& bundled) {
  ui::IOSPatchFileSummary summary;
  summary.title_id = bundled.entry.title_id;
  summary.filename = bundled.filename;
  summary.display_name = DisplayNameForPatchFile(bundled);
  summary.title_name = bundled.entry.title_name;
  summary.from_patches_folder = bundled.in_folder;
  for (const auto& [name, hashes] : bundled.entry.builds) {
    if (!bundled.entry.build_modules.contains(name)) {
      summary.executable_builds.push_back(name);
    }
  }

  // With the user's switches (EnumerateIOSPatchFilesForTitle).
  toml::table root;
  try {
    root = toml::parse(bundled.toml_content);
  } catch (const std::exception& e) {
    XELOGE("iOS patches: failed to parse {}: {}", xe::strip_pii(bundled.filename),
           xe::strip_pii(e.what()));
    return summary;
  }

  auto* patches = root["patch"].as_array();
  if (!patches) {
    return summary;
  }
  const std::string picture_screen = root["picture_setting"]["screen"].value_or(std::string());
  const toml::array* picture_alternatives = root["picture_setting"]["alternatives"].as_array();

  size_t patch_index = 0;
  for (const auto& node : *patches) {
    auto* table = node.as_table();
    if (!table) {
      ++patch_index;
      continue;
    }
    ui::IOSPatchEntrySummary patch;
    patch.patch_index = patch_index++;
    if (auto value = (*table)["name"].value<std::string>()) {
      patch.name = *value;
    }
    if (auto value = (*table)["desc"].value<std::string>()) {
      patch.description = *value;
    }
    if (auto value = (*table)["author"].value<std::string>()) {
      patch.author = *value;
    }
    // A patch that turns on by itself (aspect_auto) shows as on until the user turns it off.
    patch.is_enabled =
        (*table)["is_enabled"].value_or(false) || (*table)["aspect_auto"].value_or(false);
    patch.fills_screen = (*table)["aspect_auto"].is_boolean();
    patch.lifts_refresh_cap = !(*table)["refresh_cap"].value_or(true);
    patch.extended_edram = (*table)["edram"].value_or(std::string()) == "extended";
    patch.picture_screen = !picture_screen.empty() && patch.name == picture_screen;
    patch.picture_alternative =
        picture_alternatives &&
        std::ranges::any_of(*picture_alternatives, [&](const toml::node& name) {
          return name.value<std::string>() == patch.name;
        });
    patch.extended_edram |= patch.picture_screen && root["picture_setting"]["edram"].as_array() &&
                            !root["picture_setting"]["edram"].as_array()->empty();
    if (const toml::array* builds = (*table)["builds"].as_array()) {
      for (const toml::node& build : *builds) {
        if (auto name = build.value<std::string>()) {
          patch.builds.push_back(*name);
        }
      }
    }
    summary.patches.push_back(std::move(patch));
  }
  return summary;
}

// A patch file is for one module, so a patch of a title with code in several,
// or with several versions, is in several files. It's shown and switched once.
void JoinIOSPatchesOfSameName(std::vector<ui::IOSPatchFileSummary>* files) {
  for (size_t i = 0; i < files->size(); ++i) {
    for (ui::IOSPatchEntrySummary& patch : (*files)[i].patches) {
      for (size_t j = i + 1; j < files->size() && !patch.name.empty(); ++j) {
        std::erase_if((*files)[j].patches, [&](const ui::IOSPatchEntrySummary& other) {
          if (other.name != patch.name) {
            return false;
          }
          patch.others.emplace_back((*files)[j].filename, other.patch_index);
          patch.is_enabled |= other.is_enabled;
          patch.fills_screen |= other.fills_screen;
          patch.lifts_refresh_cap |= other.lifts_refresh_cap;
          patch.extended_edram |= other.extended_edram;
          patch.picture_screen |= other.picture_screen;
          patch.picture_alternative |= other.picture_alternative;
          return true;
        });
      }
    }
  }
  // Files without any patch were there before; those emptied above go.
  std::unordered_set<std::string> joined;
  for (const ui::IOSPatchFileSummary& file : *files) {
    for (const ui::IOSPatchEntrySummary& patch : file.patches) {
      for (const auto& other : patch.others) {
        joined.insert(other.first);
      }
    }
  }
  std::erase_if(*files, [&](const ui::IOSPatchFileSummary& file) {
    return file.patches.empty() && joined.contains(file.filename);
  });
}

// The upstream keyboard driver, playing as a controller only while a hardware keyboard is there
// (xe_host_has_hardware_keyboard: always on a Mac, on an iPhone or iPad while one is connected).
// Without one it lists no device and reports nothing connected, so games see the same
// controllers, and keystroke readers the same answers, as before the driver was built for iOS.
// A keyboard connected or removed during a game moves through the slot bindings as a controller
// does. Whether one is there is kept in a flag, set at setup and when one connects or goes, so
// the threads that read input don't ask GameController on every poll.
class HardwareKeyboardInputDriver final : public hid::InputDriver {
 public:
  HardwareKeyboardInputDriver(ui::Window* window, size_t window_z_order)
      : InputDriver(window, window_z_order),
        keyboard_(hid::keyboard::Create(window, window_z_order)) {}
  ~HardwareKeyboardInputDriver() override {
    for (id observer : observers_) {
      [NSNotificationCenter.defaultCenter removeObserver:observer];
    }
  }

  X_STATUS Setup() override {
    for (NSNotificationName name :
         {GCKeyboardDidConnectNotification, GCKeyboardDidDisconnectNotification}) {
      observers_.push_back([NSNotificationCenter.defaultCenter
          addObserverForName:name
                      object:nil
                       queue:nil
                  usingBlock:^(NSNotification*) {
                    present_ = xe_host_has_hardware_keyboard();
                    NotifyDevicesChanged();
                  }]);
    }
    present_ = xe_host_has_hardware_keyboard();
    return keyboard_->Setup();
  }
  X_RESULT GetCapabilities(uint32_t slot, uint32_t flags,
                           hid::X_INPUT_CAPABILITIES* caps) override {
    return present_ ? keyboard_->GetCapabilities(slot, flags, caps) : X_ERROR_DEVICE_NOT_CONNECTED;
  }
  X_RESULT GetState(uint32_t slot, hid::X_INPUT_STATE* state) override {
    return present_ ? keyboard_->GetState(slot, state) : X_ERROR_DEVICE_NOT_CONNECTED;
  }
  X_RESULT SetState(uint32_t slot, hid::X_INPUT_VIBRATION* vibration) override {
    return keyboard_->SetState(slot, vibration);
  }
  X_RESULT GetKeystroke(uint32_t slot, uint32_t flags, hid::X_INPUT_KEYSTROKE* keystroke) override {
    return present_ ? keyboard_->GetKeystroke(slot, flags, keystroke)
                    : X_ERROR_DEVICE_NOT_CONNECTED;
  }
  // Passthrough makes the driver a keyboard, which xam counts as connected in every slot.
  hid::InputType GetInputType() const override {
    return present_ ? keyboard_->GetInputType() : hid::InputType::Controller;
  }
  std::vector<hid::InputDeviceInfo> EnumerateDevices() override {
    if (!present_) {
      return {};
    }
    return keyboard_->EnumerateDevices();
  }
  void DiscardKeystrokes() override { keyboard_->DiscardKeystrokes(); }
  void ResetKeystrokes() override { keyboard_->ResetKeystrokes(); }

 private:
  std::unique_ptr<hid::InputDriver> keyboard_;
  std::vector<id> observers_;
  std::atomic<bool> present_{false};
};

}  // namespace

namespace {

// What a title-to-title launch carries beside its path, as the desktop
// RelaunchTitle does: the package inside a disc and the original Xbox game
// XeFu runs.
struct LaunchExtras {
  std::string package;
  std::filesystem::path xbox_disc;
  // A GPU Lab replay to run in place of a game.
  std::function<void()> replay;
  // Explicit for a user launch. Guest relaunches keep the current CPU.
  std::optional<bool> use_interpreter;
};

// Internal pause reason, beside ui::IOSWindowedAppContext::EmulationPauseReason:
// a live settings change is being applied.
constexpr uint32_t kPauseReasonLiveSettings = 1u << 8;

// How long a pause waits for the GPU worker to commit and drain its Metal work.
// The worker reaches a pause point between ring bursts, so this is normally a
// few milliseconds; the wait is bounded because a worker blocked on the guest
// (a memory wait that only a guest thread can satisfy) would never get there.
constexpr std::chrono::milliseconds kGpuPauseTimeout{3000};
// How long a pause waits for the six guest dispatch threads to settle. A fiber
// normally yields within one scheduler quantum; the long tail is a fiber inside a
// global-lock or DISPATCH_LEVEL section.
constexpr std::chrono::milliseconds kSchedulerPauseTimeout{1500};
// A live settings change keeps the game paused this long after the last change, so a slider
// drag pauses once instead of once per tick.
constexpr int64_t kLiveSettingsHoldNs = 250 * 1000 * 1000;
// iOS kills an app that has not finished terminating after about 5 s (0x8BADF00D) and
// reports it as a crash. Teardown that is still running at this point is cut short.
constexpr int64_t kTeardownDeadlineNs = INT64_C(3) * 1000 * 1000 * 1000;
// How long the emulator thread waits for the pause queue to drain before tearing down. It has to
// outlast the slowest pause still in flight (the GPU wait, the audio and XMA pauses of about 2 s
// each, the scheduler wait), or teardown frees the audio system and the scheduler under it.
constexpr std::chrono::milliseconds kResumeForTeardownTimeout =
    kGpuPauseTimeout + std::chrono::milliseconds{4000} + kSchedulerPauseTimeout +
    std::chrono::milliseconds{3000};
// How long the main thread waits for a pause before applying live settings.
constexpr std::chrono::milliseconds kLiveSettingsPauseTimeout{3000};
// How long stopping a game may take before the user is told it is stuck. A normal
// stop (guest threads terminated, GPU drained, Metal torn down) is a few seconds;
// 10 s is well past that without keeping the user staring at "Stopping game...".
constexpr std::chrono::seconds kStopWatchdogDelay{10};

// Set by CreateGraphicsSystem: whether the command processor is Metal's.
std::atomic<bool> g_graphics_is_metal{true};

// Holds the GPU worker at a pause point (see PauseEmulationNow).
struct GpuPauseHold {
  std::mutex mutex;
  std::condition_variable cv;
  bool reached = false;
  bool release = false;

  void Release() {
    std::lock_guard<std::mutex> lock(mutex);
    release = true;
    cv.notify_all();
  }
};

// One-shot completion for a block queued on a dispatch queue.
struct QueueWaiter {
  std::mutex mutex;
  std::condition_variable cv;
  bool done = false;
};

// User-facing text for a LaunchPath failure. No host paths.
std::string LaunchFailureMessage(uint32_t status) {
  char code[16];
  std::snprintf(code, sizeof(code), "%08X", status);
  return std::string(
             "The game couldn't be started. Its files may be missing, damaged or not supported. "
             "(error ") +
         code + ")";
}

constexpr const char kXboxEmulatorMissingMessage[] =
    "Original Xbox games need the Xbox 360's Xbox emulator. XeniOS doesn't include it. Install it "
    "from Files in Settings > System Software.";
constexpr const char kEmulatorSetupFailedMessage[] =
    "Xenia couldn't start the emulator. Close the app and open it again. If this keeps "
    "happening, share the log.";
constexpr const char kJitRefusedMessage[] =
    "iOS didn't let Xenia set up JIT. Start the game again to play it with the slower "
    "interpreter, or close the app and open it again to try JIT once more.";
constexpr const char kSubsystemSetupFailedMessage[] =
    "Xenia couldn't set up the game's graphics, audio or input. Close the app and open it "
    "again. If this keeps happening, share the log.";
constexpr const char kPresenterAttachFailedMessage[] =
    "Xenia couldn't attach the game to the screen. Close the app and open it again. If this "
    "keeps happening, share the log.";
constexpr const char kTitleUpdateInstallBusyMessage[] =
    "A title update is still installing. Wait for it to finish, then start the game again.";

template <typename T>
cvar::ConfigVar<T>* FindConfigVar(const char* name) {
  if (!cvar::ConfigVars) {
    return nullptr;
  }
  const auto it = cvar::ConfigVars->find(name);
  return it != cvar::ConfigVars->end() ? dynamic_cast<cvar::ConfigVar<T>*>(it->second) : nullptr;
}

// Whether ApplyDashboardSystemVersion set its values. Only on the emulator
// thread, like both functions.
bool dashboard_system_version_applied = false;

// A dashboard, like any executable in its version's folder, runs on its own
// system software: the kernel reports that version's build, as on the console
// it comes from, and for a version other than the one games use its folder is
// mounted in place of the system folder. For this launch only. Both are set at
// the game config's priority, which no config file is written from and which
// the next title's config load drops; the game the dashboard starts is a
// launch of its own, on the version games use and the configured build.
void ApplyDashboardSystemVersion(const std::filesystem::path& game_path) {
  const auto version = xe::ui::FindIOSSystemVersionForFile(game_path);
  if (!version) {
    return;
  }
  if (!version->is_default) {
    auto* system_files_path = FindConfigVar<std::filesystem::path>("system_files_path");
    if (!system_files_path) {
      return;
    }
    system_files_path->SetGameConfigValue(version->path);
    dashboard_system_version_applied = true;
  }
  // Unknown when the dashboard's version can't be read: the kernel keeps its
  // own then.
  auto* kernel_build_version = FindConfigVar<uint32_t>("kernel_build_version");
  if (kernel_build_version && version->build && version->build != cvars::kernel_build_version) {
    kernel_build_version->SetGameConfigValue(version->build);
    dashboard_system_version_applied = true;
  }
  if (dashboard_system_version_applied) {
    XELOGI("iOS: this dashboard runs on its own system software, version {}",
           version->version.empty() ? "unknown" : version->version);
  }
}

// Drops what ApplyDashboardSystemVersion set for the last launch, also for a
// launch that reads no title config.
void ClearDashboardSystemVersion() {
  if (!std::exchange(dashboard_system_version_applied, false)) {
    return;
  }
  if (auto* system_files_path = FindConfigVar<std::filesystem::path>("system_files_path")) {
    system_files_path->ClearGameConfigValue();
  }
  if (auto* kernel_build_version = FindConfigVar<uint32_t>("kernel_build_version")) {
    kernel_build_version->ClearGameConfigValue();
  }
}

}  // namespace

class EmulatorAppIOS final : public xe::ui::WindowedApp {
 public:
  static std::unique_ptr<xe::ui::WindowedApp> Create(xe::ui::WindowedAppContext& app_context) {
    return std::unique_ptr<xe::ui::WindowedApp>(new EmulatorAppIOS(app_context));
  }

  bool OnInitialize() override;
  void OnDestroy() override;

 private:
  static constexpr size_t kZOrderHidInput = 128;
  std::function<void(const std::vector<patcher::PatchApplyState>&)> patch_state_handler_;

  explicit EmulatorAppIOS(xe::ui::WindowedAppContext& app_context)
      : xe::ui::WindowedApp(app_context, "xenia") {}

  std::filesystem::path GetIOSStorageRoot() const;
  std::filesystem::path GetStorageRootForCallbacks() const;
  bool RequestGameStop(const char* reason);
  void ClearGameplayInputBlockerIfApplied();
  void ClearPresenterForTitleExit();
  void StartEmulatorThread(std::filesystem::path game_path, bool require_cpu_backend,
                           LaunchExtras extras = {});
  void StartQueuedLaunchIfIdle();
  void EmulatorThread(const std::filesystem::path& game_path, bool require_cpu_backend,
                      const LaunchExtras& extras);
  void ApplyGuestDisplayRefreshCapToWindowFromUIThread(bool capped);
  bool EnsureProfileServicesReady();
  // The system software's gamer pictures, read from its xam.xex on first use (main thread).
  const std::vector<kernel::xam::GamerPicture>& BuiltInGamerPictures();

  // Emulation pause. Reasons are set from the main thread; the pause itself runs
  // on pause_queue_, so the main thread never waits for the GPU or audio
  // workers (except ApplyLiveSettings, bounded).
  void SetEmulationPaused(ui::IOSWindowedAppContext::EmulationPauseReason reason, bool paused);
  void ApplyLiveSettings(const std::function<void()>& apply);
  // Sets a setting for the running game, at once and for the next time it runs.
  template <typename T>
  void SetForThisGame(const char* section, const char* name, const T& value);
  // Passes the postprocess_antialiasing setting to the GPU worker.
  void ApplyAntiAliasing();
  void ScheduleEmulationPauseReconcile();
  // Waits for everything queued on pause_queue_ so far. Returns false on timeout.
  bool WaitForEmulationPauseQueue(std::chrono::milliseconds timeout);
  // Runs on pause_queue_.
  void ReconcileEmulationPause();
  void PauseEmulationNow();
  void ResumeEmulationNow();
  // Called on the emulator thread: the title is running / is about to be torn
  // down (resumes first, so the GPU worker and guest threads can exit).
  void BeginEmulationPauseSession();
  void EndEmulationPauseSession();
  void ArmStopWatchdog();
  // Gives the Metal command processor the shader-wait compile boost the sheet
  // asked for, unless the device is hot. Safe to repeat; needs a live title.
  void ApplyCompileThreadBoost();

  static std::unique_ptr<apu::AudioSystem> CreateAudioSystem(cpu::Processor* processor);
  static std::unique_ptr<gpu::GraphicsSystem> CreateGraphicsSystem();
  static std::vector<std::unique_ptr<hid::InputDriver>> CreateInputDrivers(ui::Window* window);

  std::unique_ptr<Emulator> emulator_;
  // Width / height of the area the game is shown in, from the view's layout.
  double display_aspect_ = 0.0;
  std::optional<std::vector<kernel::xam::GamerPicture>> gamer_pictures_;
  std::filesystem::path storage_root_;
  std::unique_ptr<ui::Window> window_;
  std::thread emulator_thread_;
  std::atomic<bool> worker_running_{false};
  std::condition_variable launch_condition_;
  std::optional<std::tuple<std::filesystem::path, bool, LaunchExtras>> pending_worker_launch_;
  bool subsystems_ready_ = false;  // Accessed only by the emulator worker.
  std::atomic<bool> gpu_lab_replay_running_{false};
  std::atomic<bool> emulator_thread_running_{false};
  std::atomic<bool> game_stop_requested_{false};
  std::atomic<bool> shutting_down_{false};
  std::atomic<bool> gameplay_input_blocked_{false};
  std::atomic<bool> gameplay_input_blocker_applied_{false};
  std::mutex launch_mutex_;
  std::optional<std::filesystem::path> queued_launch_path_;
  LaunchExtras queued_launch_extras_;  // Of queued_launch_path_.
  // The dashboard the session started on, which its games go back to: the one
  // of the version games use, or another version's. Under launch_mutex_.
  std::filesystem::path session_dashboard_path_;
  // Set by each launch from the library: whether it is the dashboard, which
  // boots with the console's animation and which a game it starts goes back to.
  std::atomic<bool> dashboard_session_{false};
  std::atomic<bool> boot_animation_pending_{false};
  bool title_update_install_in_progress_ = false;
  std::atomic<bool> emulator_initialized_{false};
  // Set up with the patch callbacks; shared with the blocks that run checks.
  std::shared_ptr<IOSCopyPatchChecks> copy_patch_checks_;
  std::atomic<bool> emulator_cpu_initialized_{false};

  // Pause reasons currently wanted (the context's EmulationPauseReason bits plus
  // kPauseReasonLiveSettings). Written on the main thread only.
  std::atomic<uint32_t> pause_desired_{0};
  // The shader wait sheet is up, so the compile threads may use every core.
  std::atomic<bool> shader_wait_boost_requested_{false};
  id thermal_observer_ = nil;
  dispatch_queue_t pause_queue_ = nullptr;
  std::mutex pause_state_mutex_;
  bool pause_game_running_ = false;                 // pause_state_mutex_
  std::shared_ptr<GpuPauseHold> gpu_pause_hold_;    // pause_state_mutex_
  bool pause_applied_ = false;                      // pause_queue_ only
  std::atomic<bool> pause_applied_visible_{false};  // mirrors pause_applied_
  uint64_t live_settings_generation_ = 0;           // main thread only
  std::thread pause_stress_thread_;                 // XENIA_PAUSE_STRESS_MS, debug
  std::atomic<bool> pause_stress_stop_{false};

  // Stop watchdog (S17). The state outlives the app object for a delayed block.
  struct StopWatchdog {
    std::mutex mutex;
    bool alive = true;
  };
  std::shared_ptr<StopWatchdog> stop_watchdog_ = std::make_shared<StopWatchdog>();
  std::atomic<uint64_t> stop_epoch_{0};
  std::atomic<bool> stop_stuck_told_{false};
};

const std::vector<kernel::xam::GamerPicture>& EmulatorAppIOS::BuiltInGamerPictures() {
  if (!gamer_pictures_) {
    std::vector<uint8_t> xam;
    std::ifstream file(ui::IOSSystemFilesPath() / "flash" / "xam.xex", std::ios::binary);
    if (file) {
      xam.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    gamer_pictures_ = kernel::xam::ReadBuiltInGamerPictures(xam);
    // Not cached while missing: the system software may be installed later.
    if (gamer_pictures_->empty()) {
      static const std::vector<kernel::xam::GamerPicture> kNone;
      gamer_pictures_.reset();
      return kNone;
    }
  }
  return *gamer_pictures_;
}

bool EmulatorAppIOS::EnsureProfileServicesReady() {
  auto& ios_context = static_cast<ui::IOSWindowedAppContext&>(app_context());
  if (emulator_ && emulator_->kernel_state() && emulator_->kernel_state()->xam_state()) {
    ios_context.SetProfileServicesReady(true);
    return true;
  }

  ios_context.SetProfileServicesReady(false);
  if (!shutting_down_.load(std::memory_order_acquire) &&
      !emulator_thread_running_.load(std::memory_order_acquire) &&
      !emulator_initialized_.load(std::memory_order_acquire)) {
    StartEmulatorThread({}, false);
  }

  // Do not block here; callers may execute on UI-sensitive paths.
  return emulator_ && emulator_->kernel_state() && emulator_->kernel_state()->xam_state();
}

void EmulatorAppIOS::ApplyGuestDisplayRefreshCapToWindowFromUIThread(bool capped) {
  if (!window_) {
    return;
  }
  static_cast<ui::iOSWindow*>(window_.get())->SetGuestDisplayRefreshCapFromUIThread(capped);
}

std::filesystem::path EmulatorAppIOS::GetIOSStorageRoot() const {
#if XE_PLATFORM_IOS
  // The app's Documents directory (accessible via Files.app and iTunes file
  // sharing), on a Mac the desktop app's storage root, or --storage_root.
  return xe_get_ios_storage_root();
#else
  return xe::filesystem::GetUserFolder() / "Xenia";
#endif
}

std::filesystem::path EmulatorAppIOS::GetStorageRootForCallbacks() const {
  if (!storage_root_.empty()) {
    return storage_root_;
  }
  if (emulator_) {
    return emulator_->storage_root();
  }
  return std::filesystem::absolute(GetIOSStorageRoot());
}

bool EmulatorAppIOS::OnInitialize() {
  ui::IOSAudioSessionStart();

  // Set up storage paths.
  const std::filesystem::path storage_root = std::filesystem::absolute(GetIOSStorageRoot());
  storage_root_ = storage_root;

  // Create storage directories if they don't exist.
  std::filesystem::create_directories(storage_root);
  PrepareIOSPatchesDirectory(storage_root);
  XELOGI("iOS: Storage root: {}", xe::strip_pii(xe::path_to_utf8(storage_root)));

  // Without a hardware keyboard the keyboard driver's settings stay out of the config file, as
  // before the driver was built for iPhone and iPad, unless one was changed.
  config::SetConfigOmitDefaultFilter([](const cvar::IConfigVar& var) {
    return !xe_host_has_hardware_keyboard() && IOSConfigIsKeyboardDriverSetting(var);
  });
#if XE_PLATFORM_MACCATALYST
  // A Mac's storage root is the desktop app's, which Xenia Edge shares: XeniOS keeps a config,
  // and per-game configs, of its own there.
  config::config_name = "xenios.config.toml";
  config::game_config_suffix = ".xenios.config.toml";
#endif
  config::SetupConfig(storage_root);
#if XE_ARCH_ARM64
  // The profile worker temporarily selects the null CPU. Remember the
  // configured interpreter independently of that worker's setup.
  static_cast<ui::IOSWindowedAppContext&>(app_context())
      .set_interpreter_requested(cvars::cpu == "interp");
#endif
#if XE_PLATFORM_MACCATALYST
  // Builds before 2.3.0 (12010) wrote the desktop default, "tunnel", into a new xenios.config.toml,
  // which leaves the XeniOS account, friends and invites without the lobby. Once per install.
  NSString* const relay_key = @"XeniaMacSystemLinkRelayDefault";
  if (![[NSUserDefaults standardUserDefaults] boolForKey:relay_key]) {
    if (cvars::systemlink_transport == "tunnel") {
      IOSConfigSetAndSaveString("systemlink_transport", "relay");
      XELOGI("Mac: System Link transport set to relay, the XeniOS default");
    }
    [[NSUserDefaults standardUserDefaults] setBool:YES forKey:relay_key];
  }
#endif
  xe_ios_microphone_start();
  // Party voice follows the party, the Microphone choice and Party/Game Chat.
  xe_ios_party_voice_start();

  std::filesystem::path content_root = cvars::content_root;
  if (content_root.empty()) {
    content_root = storage_root / "content";
  } else if (!content_root.is_absolute()) {
    content_root = storage_root / content_root;
  }
  content_root = std::filesystem::absolute(content_root);
  std::filesystem::create_directories(content_root);
  XELOGI("iOS: Content root: {}", xe::strip_pii(xe::path_to_utf8(content_root)));

  std::filesystem::path cache_root = cvars::cache_root;
  if (cache_root.empty()) {
#if XE_PLATFORM_IOS
    xe_prepare_ios_default_cache_root();
    cache_root = xe_get_ios_default_cache_root();
#else
    cache_root = storage_root / "cache_host";
#endif
  } else if (!cache_root.is_absolute()) {
    cache_root = storage_root / cache_root;
  }
  cache_root = std::filesystem::absolute(cache_root);
  std::filesystem::create_directories(cache_root);
  XELOGI("iOS: Cache root: {}", xe::strip_pii(xe::path_to_utf8(cache_root)));

  // Create the emulator instance.
  emulator_ = std::make_unique<Emulator>("", storage_root, content_root, cache_root);
  // Emulator::Setup gives it to every patcher it makes: a title's relaunch or reset (ResetTitle,
  // after every game) makes a new one without returning here.
  patch_state_handler_ = [this, storage_root](const std::vector<patcher::PatchApplyState>& states) {
    SavePatchStates(storage_root, states);
    // A patch is missing only if no file's copy of it applied: a game's
    // campaign and multiplayer files can both have one, and only the
    // running executable's applies.
    std::set<std::string> applied;
    NSMutableArray<NSString*>* bundled = [NSMutableArray array];
    for (const auto& state : states) {
      if (state.status == patcher::PatchStatus::kApplied &&
          applied.insert(state.patch_name).second &&
          patcher::ReadBundledPatchFile(state.file).find('"' + state.patch_name + '"') !=
              std::string::npos) {
        // Only the app's own patches are named in a crash report.
        [bundled addObject:@(state.patch_name.c_str())];
      }
    }
    xe_ios_session_note_patches(bundled);
    std::map<std::pair<uint32_t, uint64_t>, std::vector<std::string>> unavailable;
    for (const auto& state : states) {
      if (state.status == patcher::PatchStatus::kNeedsUpdate && state.wanted &&
          !applied.contains(state.patch_name)) {
        auto& names = unavailable[{state.title_id, state.module_hash}];
        if (std::find(names.begin(), names.end(), state.patch_name) == names.end()) {
          names.push_back(state.patch_name);
        }
      }
    }
    for (auto& [key, names] : unavailable) {
      if (!key.first || !key.second) {
        continue;
      }
      char notice_key[64];
      std::snprintf(notice_key, sizeof(notice_key), "XeniaPatchNotice_%08X_%016llX", key.first,
                    static_cast<unsigned long long>(key.second));
      NSString* notice_defaults_key = [NSString stringWithUTF8String:notice_key];
      NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
      if ([defaults boolForKey:notice_defaults_key]) {
        continue;
      }
      [defaults setBool:YES forKey:notice_defaults_key];
      // The running game's own name; a patch file's may be another build's.
      std::string game_name = emulator_ ? emulator_->title_name() : std::string();
      if (game_name.empty()) {
        game_name = "this game";
      }
      std::string patch_names;
      for (size_t i = 0; i < names.size(); ++i) {
        if (i) {
          patch_names += i + 1 == names.size() ? " and " : ", ";
        }
        patch_names += names[i];
      }
      NSString* verb = names.size() == 1 ? @"isn't" : @"aren't";
      NSString* ending = names.size() == 1 ? @"it." : @"them.";
      NSString* message = [NSString
          stringWithFormat:@"%@ %@ available for this version of %@ yet; the game runs without %@",
                           [NSString stringWithUTF8String:patch_names.c_str()], verb,
                           [NSString stringWithUTF8String:game_name.c_str()], ending];
      dispatch_async(dispatch_get_main_queue(), ^{
        auto& context = static_cast<ui::IOSWindowedAppContext&>(app_context());
        XeniaViewController* controller = (XeniaViewController*)context.view_controller();
        [controller showStatusToast:message style:XeniaIOSStatusToastStyleInfo];
      });
    }
  };
  emulator_->SetPatchStateHandler(patch_state_handler_);
  emulator_->SetDisplayAspect(display_aspect_);
  // The crashed thread is halted for good, and with nothing on screen the game just looks stuck.
  emulator_->on_guest_crash.AddListener([this](const std::string_view crash) {
    @autoreleasepool {
      NSString* report = xe_ios_guest_crash_report(crash);
      dispatch_async(dispatch_get_main_queue(), ^{
        auto& context = static_cast<ui::IOSWindowedAppContext&>(app_context());
        XeniaViewController* controller = (XeniaViewController*)context.view_controller();
        [controller presentGuestCrashAlertWithReport:report ?: @""];
      });
    }
  });
  emulator_->on_fill_aspect_changed.AddListener([this](double) {
    // The view's frame follows the ratio the title draws at.
    static_cast<ui::IOSWindowedAppContext&>(app_context()).NotifyGuestDisplayAspectRatioChanged();
  });

  emulator_->set_on_exit_to_dashboard([this]() {
    // A game the dashboard started goes back to it, as on a console, and so
    // does every game when the dashboard is home, unless the app is already
    // stopping it.
    if ((dashboard_session_.load(std::memory_order_acquire) || xe::ui::IsIOSDashboardHome()) &&
        !game_stop_requested_.load(std::memory_order_acquire)) {
      std::lock_guard<std::mutex> lock(launch_mutex_);
      // The dashboard the session started on, whichever version's it is, or
      // else the home dashboard.
      const auto dashboard_path =
          dashboard_session_.load(std::memory_order_acquire) && !session_dashboard_path_.empty()
              ? session_dashboard_path_
              : xe::ui::IOSHomeDashboardPath();
      std::error_code ec;
      if (std::filesystem::is_regular_file(dashboard_path, ec) &&
          !queued_launch_path_.has_value()) {
        queued_launch_path_ = dashboard_path;
        queued_launch_extras_ = {};
      }
    }
    return RequestGameStop("Exit to dashboard");
  });
  // Powering off goes back to the library, never to the dashboard, as on the
  // Mac; with no handler the app would quit.
  emulator_->set_on_power_off([this]() { return RequestGameStop("Power off"); });

  // A disc swap offers the library's copies of the title's discs. It reads the
  // last scan's cache: a scan here would run on the guest thread, open and close
  // the folders' security scopes and rewrite the cache.
  emulator_->set_disc_provider([](uint32_t title_id) {
    std::vector<Emulator::TitleDisc> discs;
    @autoreleasepool {
      for (auto& game : xe::ui::LoadCachedIOSGameLibrary()) {
        if (game.title_id != title_id) {
          continue;
        }
        xe::ui::EnsureDiscoveredGameDiscList(&game);
        for (const auto& disc : game.discs) {
          // A game asking for disc 1 means the game, not its install disc.
          discs.push_back(
              {disc.label, disc.path, disc.install_disc ? uint8_t(0) : disc.disc_number});
        }
      }
    }
    return discs;
  });

  // The dashboard's Open Tray offers the library's discs.
  emulator_->set_disc_picker(xe::ui::PickIOSDashboardDisc);

  // iOS title-to-title relaunch flow:
  // 1. XamLoaderLaunchTitle invokes this callback with relaunch parameters.
  // 2. We queue the resolved target and preserve launch metadata in cvars.
  // 3. XamLoaderLaunchTitle then terminates the current title.
  // 4. Emulator thread exit triggers StartQueuedLaunchIfIdle().
  emulator_->set_on_launch_new_title(
      [this](const std::string& host_path, const std::string& launch_module, uint32_t launch_flags,
             const std::string& launch_data_hex, const std::string& xbox_disc,
             const std::string& package) {
        if (shutting_down_.load(std::memory_order_acquire)) {
          XELOGW("iOS: Ignoring title relaunch request while shutting down");
          return;
        }

        std::filesystem::path relaunch_target;
        if (!host_path.empty()) {
          relaunch_target = std::filesystem::path(host_path);
        }
        if (!launch_module.empty()) {
          std::filesystem::path launch_module_path(launch_module);
          const std::string relaunch_extension = relaunch_target.extension().string();
          const bool relaunch_target_is_xex =
              xe_strcasecmp(relaunch_extension.c_str(), ".xex") == 0;
          std::error_code relaunch_target_error;
          const bool relaunch_target_is_directory =
              std::filesystem::is_directory(relaunch_target, relaunch_target_error);
          if (relaunch_target.empty()) {
            relaunch_target = launch_module_path;
          } else if (relaunch_target_is_xex) {
            relaunch_target = relaunch_target.parent_path() / launch_module_path;
          } else if (relaunch_target_is_directory) {
            relaunch_target = relaunch_target / launch_module_path;
          }
          // Otherwise the target is a container (a GoD or STFS package, .iso or
          // .zar) with the module inside it: launch the container, and its launch
          // finds the module from cvars::launch_module, set below.
        }
        relaunch_target = relaunch_target.lexically_normal();
        if (relaunch_target.empty()) {
          XELOGW("iOS: Ignoring title relaunch request with empty target "
                 "(host_path='{}', launch_module='{}')",
                 xe::strip_pii(host_path), xe::strip_pii(launch_module));
          return;
        }

        {
          std::lock_guard<std::mutex> lock(launch_mutex_);
          queued_launch_path_ = relaunch_target;
          queued_launch_extras_ = {package, xbox_disc.empty() ? std::filesystem::path()
                                                              : std::filesystem::path(xbox_disc)};
        }

        cvars::launch_module = launch_module;
        cvars::launch_flags = launch_flags;
        cvars::launch_data = launch_data_hex;

        RequestGameStop("Title relaunch");

        XELOGI("iOS: Queued title relaunch target='{}' module='{}' flags={} "
               "data_len={} package='{}' xbox_disc={}",
               xe::strip_pii(xe::path_to_utf8(relaunch_target)), xe::strip_pii(launch_module),
               launch_flags, launch_data_hex.size(), package, !xbox_disc.empty());
      });

  emulator_->on_launch.AddListener([](uint32_t title_id, const std::string_view title_name) {
    if (title_id == 0 || title_name.empty()) {
      return;
    }
    @autoreleasepool {
      NSString* path = @((xe_get_ios_caches_path() / "title-names.plist").c_str());
      NSMutableDictionary* dict = [NSMutableDictionary dictionaryWithContentsOfFile:path];
      if (!dict) {
        dict = [NSMutableDictionary dictionary];
      }
      NSString* key = [NSString stringWithFormat:@"%08x", title_id];
      NSString* value = [[NSString alloc] initWithBytes:title_name.data()
                                                 length:title_name.size()
                                               encoding:NSUTF8StringEncoding];
      if (value && key) {
        [dict setObject:value forKey:key];
        [dict writeToFile:path atomically:YES];
      }
      [value release];
    }
  });
  // Diagnostics: the game a crash or a session belongs to, and the JIT's code
  // range, where crash frames in guest code fall.
  emulator_->on_launch.AddListener([this](uint32_t title_id, const std::string_view) {
    // A patch of the title may have lifted the cap.
    app_context().CallInUIThread([this]() {
      ApplyGuestDisplayRefreshCapToWindowFromUIThread(IsGuestDisplayRefreshCapped());
    });
    uint64_t jit_base = 0;
    uint64_t jit_size = 0;
    cpu::Processor* processor = emulator_->processor();
    if (processor && processor->backend()) {
      if (cpu::backend::CodeCache* code_cache = processor->backend()->code_cache()) {
        jit_base = code_cache->execute_base_address();
        jit_size = code_cache->total_size();
      }
    }
    xe_ios_diagnostics_note_title(title_id, jit_base, jit_size);
    const std::string& version = emulator_->title_version();
    xe_ios_diagnostics_note_game_details(
        [[[NSString alloc] initWithBytes:version.data()
                                  length:version.size()
                                encoding:NSUTF8StringEncoding] autorelease]);
  });

  // Create the display window from the Metal view in the app context.
  window_ = ui::Window::Create(app_context(), "Xenia", 1280, 720);
  if (!window_ || !window_->Open()) {
    XELOGE("iOS: Failed to create or open display window");
    return false;
  }

  XELOGI("iOS: Display window created ({}x{})", window_->GetActualPhysicalWidth(),
         window_->GetActualPhysicalHeight());
  ApplyGuestDisplayRefreshCapToWindowFromUIThread(cvars::guest_display_refresh_cap);

  // Register callbacks with the app context.
  auto& ios_context = static_cast<ui::IOSWindowedAppContext&>(app_context());

  ios_context.set_guest_display_refresh_cap_getter([]() { return IsGuestDisplayRefreshCapped(); });
  ios_context.set_guest_display_refresh_cap_setter([this](bool capped) {
    SetGuestDisplayRefreshCap(capped);
    app_context().CallInUIThread(
        [this, capped]() { ApplyGuestDisplayRefreshCapToWindowFromUIThread(capped); });
    std::lock_guard<std::mutex> lock(launch_mutex_);
    config::SaveGameConfigSetting(emulator_.get(), "GPU", "guest_display_refresh_cap", capped);
  });

  ios_context.set_present_letterbox_getter([]() {
    return cvars::present_letterbox &&
           XeniaIOSCurrentWindowScalingMode() != XeniaIOSWindowScalingModeStretch;
  });
  ios_context.set_present_letterbox_setter([this](bool enabled) {
    if (enabled && XeniaIOSCurrentWindowScalingMode() == XeniaIOSWindowScalingModeStretch) {
      enabled = false;
    }
    // At the game config's priority, which the next title's config load drops.
    // The saved game setting below takes over for later launches of this one.
    if (cvar::ConfigVars) {
      auto it = cvar::ConfigVars->find("present_letterbox");
      if (it != cvar::ConfigVars->end()) {
        if (auto* config_var = dynamic_cast<cvar::ConfigVar<bool>*>(it->second)) {
          config_var->SetGameConfigValue(enabled);
        }
      }
    }
    std::lock_guard<std::mutex> lock(launch_mutex_);
    config::SaveGameConfigSetting(emulator_.get(), "Display", "present_letterbox", enabled);
  });

  ios_context.set_display_aspect_callback([this](double aspect) {
    display_aspect_ = aspect;
    if (emulator_) {
      emulator_->SetDisplayAspect(aspect);
    }
  });
#if XE_ENABLE_TRACE_WRITER_INSTRUMENTATION == 1
  ios_context.set_frame_trace_callback([this]() -> std::string {
    std::string refusal;
    std::string trace = CaptureGpuLabFrame(emulator_.get(), &refusal);
    if (!refusal.empty()) {
      NSString* message = [NSString stringWithUTF8String:refusal.c_str()];
      XeniaViewController* controller =
          (XeniaViewController*)static_cast<ui::IOSWindowedAppContext&>(app_context())
              .view_controller();
      if (controller && message.length) {
        [controller showStatusToast:message style:XeniaIOSStatusToastStyleWarning];
      }
    }
    return trace;
  });
#endif  // XE_ENABLE_TRACE_WRITER_INSTRUMENTATION
  SetGpuLabReplayRunner([this](std::function<void()> replay) {
    // A replay may follow another (switching frames), never a game.
    if (shutting_down_.load(std::memory_order_acquire) ||
        (emulator_thread_running_.load(std::memory_order_acquire) &&
         !gpu_lab_replay_running_.load(std::memory_order_acquire))) {
      return false;
    }
    LaunchExtras extras;
    extras.replay = std::move(replay);
    StartEmulatorThread({}, false, std::move(extras));
    return true;
  });
  ios_context.set_upscaling_callbacks(
      [this]() {
        auto* graphics = emulator_ ? emulator_->graphics_system() : nullptr;
        auto* presenter =
            graphics ? static_cast<ui::metal::MetalPresenter*>(graphics->presenter()) : nullptr;
        return presenter && presenter->SupportsMetalFX();
      },
      []() { return ui::TitlePatchSupportsMetalFX(); },
      []() {
        // Temporal where it is on, else one picture at a time where that is, else off.
        return ui::TitleWantsMetalFX() ? 2 : (cvars::metal_presenter_use_metalfx ? 1 : 0);
      },
      [this](int mode) {
        // Each choice sets its own two settings, for this game: MetalFX is the one-picture
        // upscale, Temporal is the patch's.
        SetForThisGame("Metal", "metal_presenter_use_metalfx", mode == 1);
        SetForThisGame("Display", "patch_metalfx", mode == 2);
      });
  ios_context.set_frame_rate_limit_callbacks(
      []() { return uint32_t(cvars::framerate_limit); },
      [this](uint32_t limit) { SetForThisGame("GPU", "framerate_limit", limit); });
  {  // What "auto" draws at on this device.
    const XeniaIOSPictureLimits limits = XeniaIOSPictureLimitsHere();
    patcher::Patcher::SetPictureLimits(patcher::PatchPictureSize(limits.automatic),
                                       patcher::PatchPictureSize(limits.memory_max),
                                       limits.high_pixel_budget);
  }
  ios_context.set_picture_callbacks(
      [this]() {
        ui::IOSWindowedAppContext::Picture picture;
        auto* patcher = emulator_ ? emulator_->patcher() : nullptr;
        if (!patcher) {
          return picture;
        }
        const patcher::Patcher::PictureState state = patcher->Picture();
        if (!state.setting) {
          return picture;
        }
        picture.available = true;
        picture.levels = state.setting->levels;
        picture.edram = state.setting->edram;
        picture.metalfx = state.setting->metalfx;
        std::copy_n(state.setting->pixels, 3, picture.pixels);
        picture.live = state.live;
        picture.extended_edram = state.extended_edram;
        picture.alternative = state.alternative;
        picture.level = int(state.level);
        picture.automatic = int(state.automatic);
        picture.memory_max = int(state.memory_max);
        picture.why = int(state.why);
        picture.chosen_auto = cvars::screen_fill_detail == "auto";
        // What is drawn, as the GPU got it: not what the patch file says.
        if (auto* graphics = emulator_->graphics_system()) {
          std::tie(picture.width, picture.height) = graphics->GetSwapSize();
          picture.frames_per_second = graphics->GetFramesPerSecond();
        }
        picture.gpu_busy_ns = gpu::metal::gpu_timing.busy_ns.load(std::memory_order_relaxed);
        return picture;
      },
      [this](const std::string& quality) {
        SetForThisGame("General", "screen_fill_detail", quality);
        if (auto* patcher = emulator_ ? emulator_->patcher() : nullptr) {
          patcher->UpdatePictureSize();
        }
      });
  ios_context.set_screen_fill_available_callback([this]() {
    auto* patcher = emulator_ ? emulator_->patcher() : nullptr;
    return patcher && patcher->HasFillPatches();
  });
  ios_context.set_large_guest_frame_callback([this]() {
    auto* patcher = emulator_ ? emulator_->patcher() : nullptr;
    return patcher && patcher->UsesExtendedEdram();
  });
  ios_context.set_guest_display_aspect_ratio_callback([this]() {
    auto* graphics_system = emulator_ ? emulator_->graphics_system() : nullptr;
    return graphics_system ? graphics_system->GetScaledAspectRatio()
                           : std::pair<uint32_t, uint32_t>{16, 9};
  });

  // Forward layout changes (rotation, resize) to the window.
  ios_context.set_layout_changed_callback([this]() {
    if (window_) {
      static_cast<ui::iOSWindow*>(window_.get())->HandleSizeChange();
    }
  });

  ios_context.set_game_key_callback(
      [this](uint16_t hid_usage, bool down, bool shift, bool ctrl, bool alt) {
        if (window_) {
          static_cast<ui::iOSWindow*>(window_.get())->HandleKey(hid_usage, down, shift, ctrl, alt);
        }
      });

  ios_context.set_game_launch_callback([this](const std::string& path, bool use_interpreter) {
    if (shutting_down_.load(std::memory_order_acquire)) {
      XELOGW("iOS: Ignoring game launch request while shutting down");
      return;
    }

    if (path.empty()) {
      XELOGI("iOS: Profile services init requested");
    } else {
      XELOGI("iOS: Game launch requested: {}", xe::strip_pii(path));
    }
    auto game_path = std::filesystem::path(path);
    if (!game_path.empty()) {
      // User-driven launches should not reuse prior relaunch metadata.
      cvars::launch_module = "";
      cvars::launch_flags = 0;
      cvars::launch_data = "";
      const bool is_dashboard = xe::ui::IsIOSInstalledDashboardPath(game_path);
      // Going back to the dashboard from one of its games skips the boot
      // animation, as on a console.
      const bool returns_to_dashboard = is_dashboard &&
                                        dashboard_session_.load(std::memory_order_acquire) &&
                                        emulator_thread_running_.load(std::memory_order_acquire);
      dashboard_session_.store(is_dashboard, std::memory_order_release);
      boot_animation_pending_.store(is_dashboard && !returns_to_dashboard,
                                    std::memory_order_release);
      {
        std::lock_guard<std::mutex> lock(launch_mutex_);
        session_dashboard_path_ = is_dashboard ? game_path : std::filesystem::path();
      }
    }

    LaunchExtras extras;
    if (!game_path.empty()) {
      extras.use_interpreter = use_interpreter;
    }
    bool should_queue_launch = false;
    {
      std::lock_guard<std::mutex> lock(launch_mutex_);
      if (title_update_install_in_progress_) {
        XELOGW("iOS: Ignoring game launch while title update installation "
               "is in progress");
        // The UI is waiting for this launch: tell it, as for a launch that
        // failed. A game already running keeps its screen.
        if (!game_path.empty() && !emulator_thread_running_.load(std::memory_order_acquire)) {
          app_context().CallInUIThread([this]() {
            auto& context = static_cast<ui::IOSWindowedAppContext&>(app_context());
            context.NotifyGameExited();
            context.NotifyGameLaunchFailed(kTitleUpdateInstallBusyMessage);
          });
        }
        return;
      }
      if (emulator_thread_running_.load(std::memory_order_acquire)) {
        queued_launch_path_ = game_path;
        queued_launch_extras_ = std::move(extras);
        should_queue_launch = true;
      }
    }
    if (should_queue_launch) {
      XELOGI("iOS: Emulator thread is running; queued launch '{}'",
             xe::strip_pii(xe::path_to_utf8(game_path)));
      if (game_stop_requested_.load(std::memory_order_acquire)) {
        XELOGI("iOS: Current game stop already in progress; queued launch will "
               "start after teardown");
        // Told that it hangs, the player waits for it anew: say so again.
        if (stop_stuck_told_.load(std::memory_order_acquire)) {
          ArmStopWatchdog();
        }
        return;
      }
      RequestGameStop("Queued launch");
      return;
    }

    const bool require_cpu_backend = !game_path.empty();
    StartEmulatorThread(std::move(game_path), require_cpu_backend, std::move(extras));
  });

  ios_context.set_game_terminate_callback(
      [this]() { return RequestGameStop("TerminateCurrentGame"); });

  pause_queue_ = dispatch_queue_create("xenia.emulation-pause", DISPATCH_QUEUE_SERIAL);
  // The JIT tool stops the app while it prepares the code region: put that on the launch screen
  // first, so a tool that never answers leaves the screen saying what it waits for.
  cpu::backend::IOSJitMemory::SetExternalPrepareHook([](bool preparing) {
    if (preparing) {
      ui::ios::SetLaunchStageAndWaitUntilShown(ui::ios::LaunchStage::kJit, 400);
    } else {
      ui::ios::SetLaunchStage(ui::ios::LaunchStage::kPreparing);
    }
  });
  ios_context.set_emulation_pause_callback(
      [this](ui::IOSWindowedAppContext::EmulationPauseReason reason, bool paused) {
        SetEmulationPaused(reason, paused);
      });
  // The shader wait sheet holds the guest with its own reason (main thread).
  xe_ios_set_shader_wait_handler(^(BOOL waiting) {
    SetEmulationPaused(ui::IOSWindowedAppContext::EmulationPauseReason::kShaderPreparation,
                       waiting ? true : false);
    // The held game leaves the CPU to the shader compile threads: let them use every core.
    // Kept as a request, which a title that has no GPU yet gets when it launches.
    shader_wait_boost_requested_.store(waiting ? true : false, std::memory_order_release);
    dispatch_async(pause_queue_, ^{
      {
        std::lock_guard<std::mutex> lock(pause_state_mutex_);
        if (!pause_game_running_) {
          return;
        }
      }
      ApplyCompileThreadBoost();
    });
  });
  // A hot device gets no extra compile threads; a change applies at once.
  thermal_observer_ = [[[NSNotificationCenter defaultCenter]
      addObserverForName:NSProcessInfoThermalStateDidChangeNotification
                  object:nil
                   queue:nil
              usingBlock:^(NSNotification*) {
                if (!pause_queue_) {
                  return;
                }
                dispatch_async(pause_queue_, ^{
                  {
                    std::lock_guard<std::mutex> lock(pause_state_mutex_);
                    if (!pause_game_running_) {
                      return;
                    }
                  }
                  ApplyCompileThreadBoost();
                });
              }] retain];
  ios_context.set_live_settings_apply_callback(
      [this](const std::function<void()>& apply) { ApplyLiveSettings(apply); });
  ios_context.set_emulation_pause_settled_callback([this](std::function<void()> done) {
    if (!pause_queue_) {
      done();
      return;
    }
    auto shared_done = std::make_shared<std::function<void()>>(std::move(done));
    dispatch_async(pause_queue_, ^{
      app_context().CallInUIThread([shared_done]() { (*shared_done)(); });
    });
  });

  // Kick off profile/content services init in the background ahead of time so a
  // title-update install does not fail its first attempt with "still
  // initializing". Non-blocking: it just starts the headless emulator thread.
  ios_context.set_profile_services_prepare_callback([this]() { EnsureProfileServicesReady(); });

  ios_context.set_title_update_install_callback([this](const std::string& package_path,
                                                       std::string* status_out,
                                                       bool* not_title_update_out) {
    auto set_status = [&](const std::string& status) {
      if (status_out) {
        *status_out = status;
      }
    };
    auto set_not_title_update = [&](bool not_title_update) {
      if (not_title_update_out) {
        *not_title_update_out = not_title_update;
      }
    };
    set_not_title_update(false);

    if (package_path.empty()) {
      set_status("No title update package selected.");
      return false;
    }
    if (shutting_down_.load(std::memory_order_acquire)) {
      set_status("App is shutting down.");
      return false;
    }

    {
      std::lock_guard<std::mutex> lock(launch_mutex_);
      if (!emulator_) {
        set_status("Emulator is not initialized.");
        return false;
      }
      if (title_update_install_in_progress_) {
        set_status("Another title update installation is already running.");
        return false;
      }
      if (emulator_thread_running_.load(std::memory_order_acquire)) {
        set_status("Stop the current game before installing a title update.");
        return false;
      }
      title_update_install_in_progress_ = true;
    }

    struct TitleUpdateInstallScope {
      EmulatorAppIOS* app = nullptr;
      ~TitleUpdateInstallScope() {
        if (!app) {
          return;
        }
        std::lock_guard<std::mutex> lock(app->launch_mutex_);
        app->title_update_install_in_progress_ = false;
      }
    } install_scope{this};

    if (!EnsureProfileServicesReady()) {
      set_status("Profile services are still initializing. Please try again.");
      return false;
    }

    Emulator::ContentInstallEntry entry{std::filesystem::path(package_path)};
    X_STATUS parse_status = X_STATUS_UNSUCCESSFUL;
    X_STATUS install_status = X_STATUS_UNSUCCESSFUL;
    {
      std::lock_guard<std::mutex> lock(launch_mutex_);
      if (shutting_down_.load(std::memory_order_acquire)) {
        set_status("App is shutting down.");
        return false;
      }
      if (!emulator_) {
        set_status("Emulator is unavailable.");
        return false;
      }
      parse_status = emulator_->ProcessContentPackageHeader(entry.path_, entry);
    }
    if (XFAILED(parse_status) || entry.installation_state_ == Emulator::InstallState::failed) {
      set_not_title_update(true);
      set_status("Selected file is not a title update package.");
      return false;
    }

    if (entry.content_type_ != XContentType::kInstaller) {
      set_not_title_update(true);
      set_status("Selected file is not a title update package.");
      return false;
    }

    {
      std::lock_guard<std::mutex> lock(launch_mutex_);
      if (shutting_down_.load(std::memory_order_acquire)) {
        set_status("App is shutting down.");
        return false;
      }
      if (!emulator_) {
        set_status("Emulator is unavailable.");
        return false;
      }
      install_status = emulator_->InstallContentPackage(entry.path_, entry);
    }
    if (XFAILED(install_status) || entry.installation_state_ != Emulator::InstallState::installed) {
      std::string reason = entry.installation_error_message_.empty()
                               ? "Title update installation failed."
                               : entry.installation_error_message_;
      set_status(reason);
      return false;
    }

    const std::string installed_name =
        entry.name_.empty() ? std::filesystem::path(package_path).filename().string() : entry.name_;
    set_status("Installed title update: " + installed_name);
    return true;
  });

  ios_context.set_controller_state_callback([this](uint32_t user_index,
                                                   hid::X_INPUT_STATE* out_state) {
    std::lock_guard<std::mutex> lock(launch_mutex_);
    if (!out_state || !emulator_ || !emulator_->input_system()) {
      return false;
    }
    return emulator_->input_system()->GetStateForUI(user_index, 1, out_state) == X_ERROR_SUCCESS;
  });

  ios_context.set_input_devices_callbacks(
      [this]() {
        std::vector<ui::IOSInputDevice> out;
        std::lock_guard<std::mutex> lock(launch_mutex_);
        hid::InputSystem* input = emulator_ ? emulator_->input_system() : nullptr;
        if (!input) {
          return out;
        }
        auto input_lock = input->lock();
        for (const auto& device : input->EnumerateDevices()) {
          out.push_back({device.driver, device.info.driver_slot, device.info.stable_id,
                         device.info.display_name, device.bound_slot});
        }
        return out;
      },
      [this](const ui::IOSInputDevice& device, int player) {
        std::lock_guard<std::mutex> lock(launch_mutex_);
        hid::InputSystem* input = emulator_ ? emulator_->input_system() : nullptr;
        if (!input) {
          return;
        }
        auto input_lock = input->lock();
        // The same device, still listed: another one may have taken its driver slot meanwhile.
        for (const auto& listed : input->EnumerateDevices()) {
          if (listed.driver != device.driver || listed.info.stable_id != device.stable_id) {
            continue;
          }
          if (player < 0) {
            input->UnbindDevice(listed.driver, listed.info.driver_slot);
          } else {
            input->BindSlot(uint32_t(player), listed.driver, listed.info.driver_slot,
                            listed.info.stable_id, listed.info.display_name);
          }
          break;
        }
      });

  ios_context.set_gameplay_input_blocked_callback([this](bool blocked) {
    std::lock_guard<std::mutex> lock(launch_mutex_);
    gameplay_input_blocked_.store(blocked, std::memory_order_release);
    if (!emulator_ || !emulator_->input_system()) {
      gameplay_input_blocker_applied_.store(false, std::memory_order_release);
      return;
    }
    if (blocked) {
      if (!gameplay_input_blocker_applied_.exchange(true, std::memory_order_acq_rel)) {
        emulator_->input_system()->AddUIInputBlocker();
      }
    } else if (gameplay_input_blocker_applied_.exchange(false, std::memory_order_acq_rel)) {
      emulator_->input_system()->RemoveUIInputBlocker();
    }
  });

  ios_context.set_profiles_list_callback([this]() {
    std::vector<ui::IOSProfileSummary> profiles;
    if (!EnsureProfileServicesReady() || !emulator_ || !emulator_->kernel_state() ||
        !emulator_->kernel_state()->xam_state()) {
      return profiles;
    }
    auto* profile_manager = emulator_->kernel_state()->xam_state()->profile_manager();
    if (!profile_manager) {
      return profiles;
    }
    const auto* accounts = profile_manager->GetAccounts();
    profiles.reserve(accounts->size());
    for (const auto& [xuid, account] : *accounts) {
      ui::IOSProfileSummary summary;
      summary.xuid = xuid;
      summary.gamertag = account.GetGamertagString();
      uint8_t slot = profile_manager->GetUserIndexAssignedToProfile(xuid);
      summary.signed_in = slot < XUserMaxUserCount;
      summary.signed_in_slot = slot;
      summary.picture = profile_manager->GetAccountIcon(xuid);
      // Every avatar of this profile shows its picture.
      xe_set_profile_picture([NSString stringWithUTF8String:summary.gamertag.c_str()],
                             summary.picture.empty()
                                 ? nil
                                 : [NSData dataWithBytes:summary.picture.data()
                                                  length:summary.picture.size()]);
      profiles.push_back(std::move(summary));
    }
    std::sort(profiles.begin(), profiles.end(),
              [](const ui::IOSProfileSummary& a, const ui::IOSProfileSummary& b) {
                return a.gamertag < b.gamertag;
              });
    return profiles;
  });

  ios_context.set_profile_create_callback([this](const std::string& gamertag) -> uint64_t {
    if (!emulator_ || !EnsureProfileServicesReady()) {
      return uint64_t(0);
    }
    auto* profile_manager = emulator_->kernel_state()->xam_state()->profile_manager();
    if (!profile_manager) {
      return uint64_t(0);
    }
    if (!xe::kernel::xam::ProfileManager::IsGamertagValid(gamertag)) {
      return uint64_t(0);
    }

    std::set<uint64_t> before_ids;
    for (const auto& [xuid, account] : *profile_manager->GetAccounts()) {
      before_ids.insert(xuid);
    }

    if (!profile_manager->CreateProfile(gamertag, false)) {
      return uint64_t(0);
    }

    for (const auto& [xuid, account] : *profile_manager->GetAccounts()) {
      if (!before_ids.contains(xuid)) {
        return xuid;
      }
    }
    return uint64_t(0);
  });

  ios_context.set_title_open_callback([this]() { return emulator_ && emulator_->is_title_open(); });

  ios_context.set_profile_delete_callback([this](uint64_t xuid) {
    if (!EnsureProfileServicesReady() || !emulator_ || emulator_->is_title_open() ||
        !emulator_->kernel_state() || !emulator_->kernel_state()->xam_state()) {
      return false;
    }
    auto* profile_manager = emulator_->kernel_state()->xam_state()->profile_manager();
    return profile_manager && profile_manager->GetAccount(xuid) &&
           profile_manager->DeleteProfile(xuid);
  });

  ios_context.set_gamer_pictures_list_callback([this]() {
    std::vector<ui::IOSGamerPicture> list;
    for (const auto& picture : BuiltInGamerPictures()) {
      list.push_back({picture.key, picture.large});
    }
    return list;
  });

  ios_context.set_gamer_picture_set_callback([this](uint64_t xuid, const std::string& key) {
    if (!emulator_ || !emulator_->kernel_state() || !emulator_->kernel_state()->xam_state()) {
      return false;
    }
    for (const auto& picture : BuiltInGamerPictures()) {
      if (picture.key == key) {
        return emulator_->kernel_state()->xam_state()->user_tracker()->SetGamerPicture(xuid,
                                                                                       picture);
      }
    }
    return false;
  });

  ios_context.set_profile_sign_in_callback([this](uint64_t xuid, uint32_t user_index) {
    if (!EnsureProfileServicesReady() || !emulator_ || !emulator_->kernel_state() ||
        !emulator_->kernel_state()->xam_state()) {
      return false;
    }
    auto* profile_manager = emulator_->kernel_state()->xam_state()->profile_manager();
    if (!profile_manager || !profile_manager->GetAccount(xuid)) {
      return false;
    }

    if (user_index == ui::IOSWindowedAppContext::kSignInFromMenu) {
      for (uint8_t slot = 0; slot < XUserMaxUserCount; ++slot) {
        if (profile_manager->GetProfile(slot)) {
          profile_manager->Logout(slot, false);
        }
      }
      profile_manager->Login(xuid, 0, true);
    } else {
      // Into the asking player's slot, leaving the others signed in.
      uint32_t slot = user_index;
      if (slot >= XUserMaxUserCount && emulator_->input_system()) {
        slot = emulator_->input_system()->GetLastUsedSlot();
      }
      profile_manager->Login(xuid, uint8_t(slot < XUserMaxUserCount ? slot : 0), true);
    }
    return profile_manager->GetProfile(xuid) != nullptr;
  });

  // Friends and game invites at the library: the profile in slot 0 stays online while the app
  // is open (ios_live_social_bridge).
  {
    XeniaIOSLiveSocialHost live_host;
    live_host.storage_root = GetStorageRootForCallbacks();
    live_host.active_profile = [this]() -> std::optional<XeniaIOSLiveProfile> {
      if (!emulator_ || !emulator_->kernel_state() || !emulator_->kernel_state()->xam_state()) {
        EnsureProfileServicesReady();
        return std::nullopt;
      }
      auto* profiles = emulator_->kernel_state()->xam_state()->profile_manager();
      const auto* profile = profiles ? profiles->GetProfile(uint8_t(0)) : nullptr;
      if (!profile) {
        return std::nullopt;
      }
      XeniaIOSLiveProfile result;
      result.xuid = profile->xuid();
      result.online_xuid = profile->GetOnlineXUID();
      result.gamertag = profile->name();
      result.live_enabled = profile->IsLiveEnabled();
      return result;
    };
    live_host.profiles_busy = [this]() {
      return !static_cast<ui::IOSWindowedAppContext&>(app_context()).ProfileServicesReady() ||
             !emulator_ || !emulator_->kernel_state() || !emulator_->kernel_state()->xam_state();
    };
    live_host.enable_online = [this](uint64_t xuid) {
      if (!emulator_ || !emulator_->kernel_state() || !emulator_->kernel_state()->xam_state()) {
        return false;
      }
      auto* profiles = emulator_->kernel_state()->xam_state()->profile_manager();
      const auto* account = profiles ? profiles->GetAccount(xuid) : nullptr;
      if (!account) {
        return false;
      }
      xe::kernel::xam::X_XAMACCOUNTINFO updated = *account;
      updated.ToggleLiveFlag(true);
      return profiles->UpdateAccount(xuid, &updated);
    };
    live_host.set_online_xuid = [this](uint64_t xuid, uint64_t online_xuid) {
      if (!emulator_ || !emulator_->kernel_state() || !emulator_->kernel_state()->xam_state()) {
        return;
      }
      auto* profiles = emulator_->kernel_state()->xam_state()->profile_manager();
      const auto* account = profiles ? profiles->GetAccount(xuid) : nullptr;
      if (account && account->xuid_online != online_xuid) {
        xe::kernel::xam::X_XAMACCOUNTINFO updated = *account;
        updated.xuid_online = online_xuid;
        profiles->UpdateAccount(xuid, &updated);
      }
    };
    live_host.profiles = [this]() {
      std::vector<XeniaIOSLiveProfile> result;
      if (!emulator_ || !emulator_->kernel_state() || !emulator_->kernel_state()->xam_state()) {
        return result;
      }
      auto* profiles = emulator_->kernel_state()->xam_state()->profile_manager();
      if (!profiles) {
        return result;
      }
      for (const auto& [xuid, account] : *profiles->GetAccounts()) {
        XeniaIOSLiveProfile entry;
        entry.xuid = xuid;
        entry.online_xuid = account.GetOnlineXUID();
        entry.gamertag = account.GetGamertagString();
        entry.live_enabled = account.IsLiveEnabled();
        result.push_back(std::move(entry));
      }
      return result;
    };
    live_host.disable_online = [this](uint64_t xuid) {
      if (!emulator_ || !emulator_->kernel_state() || !emulator_->kernel_state()->xam_state()) {
        return false;
      }
      auto* profiles = emulator_->kernel_state()->xam_state()->profile_manager();
      const auto* account = profiles ? profiles->GetAccount(xuid) : nullptr;
      if (!account) {
        return false;
      }
      xe::kernel::xam::X_XAMACCOUNTINFO updated = *account;
      updated.ToggleLiveFlag(false);
      return profiles->UpdateAccount(xuid, &updated);
    };
    live_host.rename_profile = [this](uint64_t xuid, const std::string& gamertag) {
      if (!emulator_ || !emulator_->kernel_state() || !emulator_->kernel_state()->xam_state() ||
          !xe::kernel::xam::ProfileManager::IsGamertagValid(gamertag)) {
        return false;
      }
      auto* profiles = emulator_->kernel_state()->xam_state()->profile_manager();
      const auto* account = profiles ? profiles->GetAccount(xuid) : nullptr;
      if (!account) {
        return false;
      }
      if (account->GetGamertagString() == gamertag) {
        return true;
      }
      xe::kernel::xam::X_XAMACCOUNTINFO updated = *account;
      std::memset(updated.gamertag, 0, sizeof(updated.gamertag));
      xe::string_util::copy_and_swap_truncating(updated.gamertag, xe::to_utf16(gamertag),
                                                xe::countof(updated.gamertag));
      return profiles->UpdateAccount(xuid, &updated);
    };
    live_host.adopt_account = [this](uint64_t online_xuid,
                                     const std::string& gamertag) -> uint64_t {
      if (!online_xuid || !EnsureProfileServicesReady() || !emulator_ ||
          !emulator_->kernel_state() || !emulator_->kernel_state()->xam_state()) {
        return 0;
      }
      auto* profiles = emulator_->kernel_state()->xam_state()->profile_manager();
      if (!profiles) {
        return 0;
      }
      uint64_t xuid = 0;
      for (const auto& [id, account] : *profiles->GetAccounts()) {
        if (account.GetOnlineXUID() == online_xuid) {
          xuid = id;
          break;
        }
      }
      if (xuid) {
        const auto* account = profiles->GetAccount(xuid);
        if (!account->IsLiveEnabled()) {
          xe::kernel::xam::X_XAMACCOUNTINFO updated = *account;
          updated.ToggleLiveFlag(true);
          profiles->UpdateAccount(xuid, &updated);
        }
      } else {
        // The account's gamertag comes with the first sign-in; until then, a placeholder.
        const std::string name =
            xe::kernel::xam::ProfileManager::IsGamertagValid(gamertag) ? gamertag : "Player";
        xe::kernel::xam::X_XAMACCOUNTINFO account = {};
        xe::string_util::copy_and_swap_truncating(account.gamertag, xe::to_utf16(name),
                                                  xe::countof(account.gamertag));
        account.ToggleLiveFlag(true);
        account.xuid_online = online_xuid;
        xuid = xe::kernel::xam::GenerateXuid();
        if (!profiles->CreateProfile(&account, xuid) || !profiles->UpdateAccount(xuid, &account)) {
          XELOGE("Live account: couldn't make a profile for the linked account");
          return 0;
        }
        profiles->DismountProfile(xuid);
      }
      for (uint8_t slot = 0; slot < XUserMaxUserCount; ++slot) {
        if (profiles->GetProfile(slot)) {
          profiles->Logout(slot, false);
        }
      }
      profiles->Login(xuid, 0, true);
      return profiles->GetProfile(xuid) ? xuid : 0;
    };
    xe_ios_live_social_install(std::move(live_host));
  }

  // Profile files (.xeniosprofile) for the account screens: export, and import of one
  // opened from AirDrop or Files.
  {
    XeniaIOSProfileDataHost data_host;
    data_host.content_root = [this]() {
      return emulator_ ? emulator_->content_root() : std::filesystem::path();
    };
    // Asked from the import's own thread too: launches change the title under launch_mutex_.
    data_host.profile_in_game = [this](uint64_t xuid) {
      std::lock_guard<std::mutex> lock(launch_mutex_);
      if (!emulator_ || !emulator_->is_title_open() || !emulator_->kernel_state() ||
          !emulator_->kernel_state()->xam_state()) {
        return false;
      }
      auto* profiles = emulator_->kernel_state()->xam_state()->profile_manager();
      return profiles && profiles->GetProfile(xuid) != nullptr;
    };
    data_host.profile_imported = [this](uint64_t xuid, bool created) {
      std::lock_guard<std::mutex> lock(launch_mutex_);
      // Not up yet: the profile manager finds the files when it starts.
      if (!emulator_ || !emulator_->kernel_state() || !emulator_->kernel_state()->xam_state()) {
        return;
      }
      auto* profiles = emulator_->kernel_state()->xam_state()->profile_manager();
      if (!profiles) {
        return;
      }
      // Reading the account mounts and dismounts the profile, so a signed-in one leaves its
      // slot for that and comes back with the imported account and GPDs.
      const uint8_t slot = profiles->GetUserIndexAssignedToProfile(xuid);
      const bool signed_in = slot < XUserMaxUserCount && profiles->GetProfile(slot) &&
                             profiles->GetProfile(slot)->xuid() == xuid;
      if (signed_in) {
        profiles->Logout(slot, false);
      }
      profiles->ReloadProfile(xuid);
      if (signed_in) {
        profiles->Login(xuid, slot, true);
      } else if (created && !profiles->IsAnyProfileSignedIn()) {
        profiles->Login(xuid, 0, true);
      }
    };
    xe_ios_profile_data_install(std::move(data_host));
  }

  ios_context.set_achievements_snapshot_callback([this](uint32_t user_index, uint32_t title_id) {
    ui::IOSAchievementsSnapshot snapshot;
    std::lock_guard<std::mutex> lock(launch_mutex_);
    if (!emulator_ || !emulator_->kernel_state() || !emulator_->kernel_state()->xam_state()) {
      return snapshot;
    }

    auto* xam_state = emulator_->kernel_state()->xam_state();
    auto* profile = xam_state->GetUserProfile(user_index);
    if (!profile) {
      return snapshot;
    }

    uint32_t resolved_title_id = title_id;
    if (!resolved_title_id && xam_state->spa_info()) {
      resolved_title_id = xam_state->spa_info()->title_id();
    }
    if (!resolved_title_id) {
      return snapshot;
    }

    snapshot.title_id = resolved_title_id;
    auto title_info =
        xam_state->user_tracker()->GetUserTitleInfo(profile->xuid(), resolved_title_id);
    if (title_info) {
      snapshot.title_name = xe::to_utf8(title_info->title_name);
      snapshot.achievements_total = title_info->achievements_count;
      snapshot.achievements_unlocked = title_info->unlocked_achievements_count;
      snapshot.gamerscore_total = title_info->gamerscore_amount;
      snapshot.gamerscore_earned = title_info->title_earned_gamerscore;
    }

    const auto achievements =
        xam_state->achievement_manager()->GetTitleAchievements(profile->xuid(), resolved_title_id);
    snapshot.achievements.reserve(achievements.size());
    uint32_t computed_unlocked = 0;
    uint32_t computed_total_score = 0;
    uint32_t computed_earned_score = 0;
    for (const auto& achievement : achievements) {
      ui::IOSAchievementEntry entry;
      entry.achievement_id = achievement.achievement_id;
      entry.gamerscore = achievement.gamerscore;
      entry.flags = achievement.flags;
      entry.unlocked = achievement.IsUnlocked();
      entry.unlocked_online = achievement.IsUnlockedOnline();
      entry.show_unachieved =
          (achievement.flags &
           static_cast<uint32_t>(kernel::xam::AchievementFlags::kShowUnachieved)) != 0;
      entry.title = xe::to_utf8(achievement.achievement_name);
      entry.unlocked_description = xe::to_utf8(achievement.unlocked_description);
      entry.locked_description = xe::to_utf8(achievement.locked_description);

      const auto icon = xam_state->achievement_manager()->GetAchievementIcon(
          profile->xuid(), resolved_title_id, achievement.achievement_id);
      entry.icon_data.assign(icon.begin(), icon.end());

      computed_total_score += achievement.gamerscore;
      if (entry.unlocked) {
        ++computed_unlocked;
        computed_earned_score += achievement.gamerscore;
      }
      snapshot.achievements.push_back(std::move(entry));
    }

    if (!snapshot.achievements_total) {
      snapshot.achievements_total = static_cast<uint32_t>(snapshot.achievements.size());
    }
    if (!snapshot.achievements_unlocked) {
      snapshot.achievements_unlocked = computed_unlocked;
    }
    if (!snapshot.gamerscore_total) {
      snapshot.gamerscore_total = computed_total_score;
    }
    if (!snapshot.gamerscore_earned) {
      snapshot.gamerscore_earned = computed_earned_score;
    }
    return snapshot;
  });

  {
    auto checks = std::make_shared<IOSCopyPatchChecks>();
    checks->store =
        std::make_unique<app::CopyPatchStore>(xe_get_ios_caches_path() / "patch-checks.json");
    checks->folders = [this]() {
      std::lock_guard<std::mutex> lock(launch_mutex_);
      return std::make_pair(
          IOSPatchesDirectory(GetStorageRootForCallbacks()),
          emulator_ ? emulator_->content_root() / "0000000000000000" : std::filesystem::path());
    };
    checks->game_running = [this]() { return emulator_ && emulator_->is_title_open(); };
    xe_ios_track_app_state();
    checks->pass_queue = dispatch_queue_create(
        "jp.xenios.patch-check-pass",
        dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
    copy_patch_checks_ = checks;
  }
  ios_context.set_copy_patch_callbacks(
      // A page that opens: its copy now, each on a thread of its own.
      [checks = copy_patch_checks_](const std::string& copy, std::function<void(bool)> done) {
        if (checks->stopping.load()) {
          return;
        }
        {
          std::lock_guard<std::mutex> lock(checks->mutex);
          if (!checks->page_checks.insert(copy).second) {
            return;
          }
        }
        auto done_copy = std::make_shared<std::function<void(bool)>>(std::move(done));
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
          bool changed = false;
          (void)checks->Check(copy, &changed);
          {
            std::lock_guard<std::mutex> lock(checks->mutex);
            checks->page_checks.erase(copy);
          }
          dispatch_async(dispatch_get_main_queue(), ^{
            if (*done_copy) {
              (*done_copy)(changed);
            }
          });
        });
      },
      [checks = copy_patch_checks_](const std::string& copy) {
        const auto last = checks->store->Last(copy);
        return last ? std::string(app::CopyCheckFailureName(last->failure)) : std::string();
      },
      // After a scan: every copy, a few at a time (each holds an executable's
      // image); a newer pass replaces it.
      [checks = copy_patch_checks_](std::vector<std::string> copies,
                                    std::function<void(uint32_t)> changed) {
        const uint64_t pass = ++checks->pass;
        auto list = std::make_shared<std::vector<std::string>>(std::move(copies));
        auto on_change = std::make_shared<std::function<void(uint32_t)>>(std::move(changed));
        dispatch_async(checks->pass_queue, ^{
          checks->store->Keep(std::set<std::string>(list->begin(), list->end()));
          const auto start = std::chrono::steady_clock::now();
          auto next = std::make_shared<std::atomic<size_t>>(0);
          auto done = std::make_shared<std::atomic<size_t>>(0);
          const size_t workers = std::clamp<size_t>(std::thread::hardware_concurrency() / 3, 1, 4);
          dispatch_apply(workers, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^(size_t) {
            for (size_t i; (i = (*next)++) < list->size();) {
              // Waits while a game runs, a scan reads the library or the app is in the background.
              while (!checks->stopping.load() && checks->Paused() && pass == checks->pass.load()) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
              }
              if (pass != checks->pass.load() || checks->stopping.load()) {
                return;
              }
              bool changed_copy = false;
              const auto check = checks->Check((*list)[i], &changed_copy);
              ++*done;
              if (changed_copy && check.title_id) {
                const uint32_t title_id = check.title_id;
                dispatch_async(dispatch_get_main_queue(), ^{
                  if (*on_change) {
                    (*on_change)(title_id);
                  }
                });
              }
            }
          });
          if (pass != checks->pass.load() || checks->stopping.load()) {
            return;
          }
          XELOGI("Patch check: library pass, {} copies in {} ms", done->load(),
                 std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - start)
                     .count());
        });
      },
      [checks = copy_patch_checks_](bool running) { checks->scans += running ? 1 : -1; });

  ios_context.set_patch_files_list_callback([this](uint32_t title_id, const std::string& copy) {
    std::filesystem::path storage_root;
    {
      std::lock_guard<std::mutex> lock(launch_mutex_);
      if (!title_id) {
        return std::vector<ui::IOSPatchFileSummary>();
      }
      storage_root = GetStorageRootForCallbacks();
    }

    std::vector<ui::IOSPatchFileSummary> summaries;
    auto patch_files = EnumerateIOSPatchFilesForTitle(storage_root, title_id);
    summaries.reserve(patch_files.size());
    for (const auto& patch_file : patch_files) {
      summaries.push_back(BuildIOSPatchFileSummary(patch_file));
    }
    // The patcher reports one outcome per file and patch name. Attach the
    // current title's outcomes to the saved switches shown in this sheet: the
    // running game's, else the copy's check, else the title's last run.
    {
      auto states = LoadPatchStates(storage_root, title_id);
      if (!copy.empty() && copy_patch_checks_) {
        if (auto check = copy_patch_checks_->store->Last(copy);
            check && check->checked() && check->title_id == title_id) {
          states = std::move(check->patches);
        }
      }
      if (emulator_ && emulator_->patcher()) {
        auto live_states = emulator_->patcher()->PatchStates();
        if (std::any_of(live_states.begin(), live_states.end(),
                        [&](const auto& state) { return state.title_id == title_id; })) {
          states = std::move(live_states);
        }
      }
      for (auto& file : summaries) {
        for (const auto& state : states) {
          if (state.title_id == title_id && state.file == file.filename && state.module_hash) {
            file.module_hash = state.module_hash;
            file.build = state.build;
            break;
          }
        }
        for (auto& patch : file.patches) {
          for (const auto& state : states) {
            if (state.title_id != title_id || state.file != file.filename ||
                state.patch_name != patch.name) {
              continue;
            }
            switch (state.status) {
              case patcher::PatchStatus::kApplied:
                patch.apply_status = "applied";
                break;
              case patcher::PatchStatus::kNeedsUpdate:
                patch.apply_status = "needs_update";
                patch.apply_reason = state.reason;
                break;
              case patcher::PatchStatus::kOff:
                break;
            }
            break;
          }
        }
      }
    }
    std::sort(summaries.begin(), summaries.end(),
              [](const ui::IOSPatchFileSummary& a, const ui::IOSPatchFileSummary& b) {
                return a.display_name < b.display_name;
              });
    JoinIOSPatchesOfSameName(&summaries);
    return summaries;
  });

  ios_context.set_patch_discovery_summary_callback([this](uint32_t title_id) {
    std::filesystem::path storage_root;
    {
      std::lock_guard<std::mutex> lock(launch_mutex_);
      storage_root = GetStorageRootForCallbacks();
    }
    ui::IOSPatchDiscoverySummary summary;
    (void)EnumerateIOSPatchFilesForTitle(storage_root, title_id, &summary);
    return summary;
  });

  ios_context.set_patch_set_enabled_callback([this](uint32_t title_id, const std::string& filename,
                                                    size_t patch_index, bool enabled,
                                                    std::string* status_out) {
    auto set_status = [&](const std::string& status) {
      if (status_out) {
        *status_out = status;
      }
    };
    if (!title_id || filename.empty()) {
      set_status("No patch file was selected.");
      return false;
    }

    std::filesystem::path storage_root;
    {
      std::lock_guard<std::mutex> lock(launch_mutex_);
      storage_root = GetStorageRootForCallbacks();
    }

    auto patch_files = EnumerateIOSPatchFilesForTitle(storage_root, title_id);
    auto patch_file_it = std::find_if(patch_files.begin(), patch_files.end(),
                                      [&](const patcher::PatchSourceFile& patch_file) {
                                        return patch_file.filename == filename;
                                      });
    if (patch_file_it == patch_files.end()) {
      set_status("Patch file was not found.");
      return false;
    }

    // The switch is the user's, saved apart from the file (switches.toml), so a newer file keeps
    // it.
    const auto& patches = patch_file_it->entry.patch_info;
    if (patch_index >= patches.size() ||
        !patcher::SaveSwitch(IOSPatchesDirectory(storage_root),
                             xe::path_to_utf8(xe::to_path(filename).filename()),
                             patches[patch_index].patch_name, enabled)) {
      set_status("Failed updating patch state.");
      return false;
    }
    set_status("Saved. Takes effect on next launch.");
    return true;
  });

  XELOGI("iOS: EmulatorAppIOS initialized successfully");
  return true;
}

void EmulatorAppIOS::SetEmulationPaused(ui::IOSWindowedAppContext::EmulationPauseReason reason,
                                        bool paused) {
  const uint32_t bit = static_cast<uint32_t>(reason);
  const uint32_t before = paused ? pause_desired_.fetch_or(bit, std::memory_order_acq_rel)
                                 : pause_desired_.fetch_and(~bit, std::memory_order_acq_rel);
  if (((before & bit) != 0) == paused) {
    return;
  }
  ScheduleEmulationPauseReconcile();
}

template <typename T>
void EmulatorAppIOS::SetForThisGame(const char* section, const char* name, const T& value) {
  // At the game config's priority, which the next title's config load drops. The saved game
  // setting takes over for later launches of this one.
  if (cvar::ConfigVars) {
    auto it = cvar::ConfigVars->find(name);
    if (it != cvar::ConfigVars->end()) {
      if (auto* config_var = dynamic_cast<cvar::ConfigVar<T>*>(it->second)) {
        config_var->SetGameConfigValue(value);
      }
    }
  }
  XELOGI("iOS: {} = {} for this game", name, value);
  std::lock_guard<std::mutex> lock(launch_mutex_);
  config::SaveGameConfigSetting(emulator_.get(), section, name, value);
}

void EmulatorAppIOS::ApplyAntiAliasing() {
  gpu::GraphicsSystem* graphics = emulator_ ? emulator_->graphics_system() : nullptr;
  if (gpu::CommandProcessor* processor = graphics ? graphics->command_processor() : nullptr) {
    using Effect = gpu::CommandProcessor::SwapPostEffect;
    const std::string& name = cvars::postprocess_antialiasing;
    processor->SetDesiredSwapPostEffect(name == "fxaa"           ? Effect::kFxaa
                                        : name == "fxaa_extreme" ? Effect::kFxaaExtreme
                                                                 : Effect::kNone);
  }
}

void EmulatorAppIOS::ApplyLiveSettings(const std::function<void()>& apply) {
  bool game_running;
  {
    std::lock_guard<std::mutex> lock(pause_state_mutex_);
    game_running = pause_game_running_;
  }
  if (!game_running || !pause_queue_) {
    apply();
    return;
  }
  // The caller needs |apply| to have run on return, so the first change of a burst waits
  // (bounded) for the pause. The pause is then held until kLiveSettingsHoldNs after the last
  // change, so the following changes find the game already paused and do not wait.
  const uint64_t generation = ++live_settings_generation_;
  pause_desired_.fetch_or(kPauseReasonLiveSettings, std::memory_order_acq_rel);
  ScheduleEmulationPauseReconcile();
  if (!pause_applied_visible_.load(std::memory_order_acquire) &&
      !WaitForEmulationPauseQueue(kLiveSettingsPauseTimeout)) {
    XELOGW("iOS: the game did not pause in time; applying live settings anyway");
  }
  apply();
  if (auto* patcher = emulator_ ? emulator_->patcher() : nullptr) {
    patcher->UpdatePictureSize();
  }
  // The picture's resolution follows MetalFX Upscaling.
  [static_cast<ui::IOSWindowedAppContext&>(app_context()).view_controller().view setNeedsLayout];
  // The GPU worker caches the occlusion query mode when the game starts. Queued behind the
  // pause, the switch runs on the worker as the game resumes, with the GPU idle.
  dispatch_async(pause_queue_, ^{
    {
      std::lock_guard<std::mutex> lock(pause_state_mutex_);
      if (!pause_game_running_) {
        return;
      }
    }
    Emulator* emulator = emulator_.get();
    gpu::GraphicsSystem* graphics = emulator ? emulator->graphics_system() : nullptr;
    if (gpu::CommandProcessor* processor = graphics ? graphics->command_processor() : nullptr) {
      processor->ReloadZPDMode();
    }
    ApplyAntiAliasing();
  });
  auto watchdog = stop_watchdog_;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, kLiveSettingsHoldNs), dispatch_get_main_queue(),
                 ^{
                   std::lock_guard<std::mutex> lock(watchdog->mutex);
                   // |this| is valid while |alive|: OnDestroy clears it on the main thread.
                   if (!watchdog->alive || generation != live_settings_generation_) {
                     return;
                   }
                   pause_desired_.fetch_and(~kPauseReasonLiveSettings, std::memory_order_acq_rel);
                   ScheduleEmulationPauseReconcile();
                 });
}

void EmulatorAppIOS::ScheduleEmulationPauseReconcile() {
  if (!pause_queue_) {
    return;
  }
  dispatch_async(pause_queue_, ^{
    ReconcileEmulationPause();
  });
}

bool EmulatorAppIOS::WaitForEmulationPauseQueue(std::chrono::milliseconds timeout) {
  if (!pause_queue_) {
    return true;
  }
  auto waiter = std::make_shared<QueueWaiter>();
  dispatch_async(pause_queue_, ^{
    std::lock_guard<std::mutex> lock(waiter->mutex);
    waiter->done = true;
    waiter->cv.notify_all();
  });
  std::unique_lock<std::mutex> lock(waiter->mutex);
  return waiter->cv.wait_for(lock, timeout, [&waiter]() { return waiter->done; });
}

void EmulatorAppIOS::ReconcileEmulationPause() {
  while (true) {
    bool want;
    {
      std::lock_guard<std::mutex> lock(pause_state_mutex_);
      want = pause_game_running_ && pause_desired_.load(std::memory_order_acquire) != 0;
    }
    if (want == pause_applied_) {
      return;
    }
    if (want) {
      PauseEmulationNow();
    } else {
      ResumeEmulationNow();
    }
    pause_applied_ = want;
    pause_applied_visible_.store(want, std::memory_order_release);
  }
}

void EmulatorAppIOS::PauseEmulationNow() {
  Emulator* emulator = emulator_.get();
  if (!emulator || !emulator->kernel_state()) {
    return;
  }
  // Teardown ends the session and waits for this to return, so each stage first checks that the
  // title is still live. The resume that follows an abandoned pause undoes the stages done.
  auto session_live = [this]() {
    std::lock_guard<std::mutex> lock(pause_state_mutex_);
    return pause_game_running_;
  };
  if (!session_live()) {
    return;
  }
  XELOGI("iOS: pausing emulation");

  // GPU first, then audio, then guest threads, like Emulator::Pause. The GPU
  // worker can be waiting for a value only a guest thread writes (a memory wait
  // in the ring), and it only reaches the pause point once that is written.
  // Emulator::Pause itself is not used: it host-suspends every XThread's host
  // thread, and fiber threads have none (thread() is null), so it would crash.
  // CommandProcessor::Pause is not used either: it waits without a timeout.
  if (auto* graphics = emulator->graphics_system()) {
    if (auto* processor = graphics->command_processor()) {
      auto hold = std::make_shared<GpuPauseHold>();
      const bool metal = g_graphics_is_metal.load(std::memory_order_acquire);
      {
        std::lock_guard<std::mutex> lock(pause_state_mutex_);
        gpu_pause_hold_ = hold;
      }
      // Runs on the GPU worker between ring bursts. Commits the open command
      // buffer and waits for the GPU to finish everything submitted, because
      // iOS does not allow GPU work to be in flight after the app backgrounds.
      processor->CallInThread([hold, metal, processor]() {
        if (metal) {
          gpu::metal::MetalGraphicsSystem::AwaitGpuIdleOnWorkerThread(processor);
        }
        std::unique_lock<std::mutex> lock(hold->mutex);
        hold->reached = true;
        hold->cv.notify_all();
        hold->cv.wait(lock, [&hold]() { return hold->release; });
      });
      std::unique_lock<std::mutex> lock(hold->mutex);
      if (!hold->cv.wait_for(lock, kGpuPauseTimeout, [&hold]() { return hold->reached; })) {
        XELOGW("iOS: the GPU worker did not reach a pause point in {} ms",
               static_cast<int>(kGpuPauseTimeout.count()));
      }
    }
  }

  if (!session_live()) {
    return;
  }
  if (auto* audio = emulator->audio_system()) {
    audio->Pause();
  }
  if (!session_live()) {
    return;
  }

  // Guest threads run as fibers on six dispatch threads. Stop the dispatch
  // threads: running fibers yield at their next safepoint and nothing new starts,
  // including threads created while launching (the scheduler may not have started
  // yet, its dispatch threads then start held). No guest suspend counts are
  // touched and the object table (global critical region) is not walked, so a
  // fiber parked holding the global lock cannot wedge this queue. Host threads
  // (GPU, audio, vblank, kernel dispatch) are not touched: suspending a host
  // thread that holds a lock can deadlock the process.
  if (auto* scheduler = emulator->kernel_state()->guest_scheduler()) {
    uint32_t pending_cpus = 0;
    if (!scheduler->PauseDispatch(kSchedulerPauseTimeout, &pending_cpus)) {
      XELOGW("iOS: guest CPUs {:#x} did not settle in {} ms; they hold at their next slice",
             pending_cpus, static_cast<int>(kSchedulerPauseTimeout.count()));
    }
  }
  XELOGI("iOS: emulation paused");
}

void EmulatorAppIOS::ResumeEmulationNow() {
  Emulator* emulator = emulator_.get();
  XELOGI("iOS: resuming emulation");
  if (emulator) {
    if (auto* audio = emulator->audio_system()) {
      audio->Resume();
    }
  }
  if (emulator && emulator->kernel_state()) {
    if (auto* scheduler = emulator->kernel_state()->guest_scheduler()) {
      scheduler->ResumeDispatch();
    }
  }
  std::shared_ptr<GpuPauseHold> hold;
  {
    std::lock_guard<std::mutex> lock(pause_state_mutex_);
    hold = std::move(gpu_pause_hold_);
  }
  if (hold) {
    hold->Release();
  }
}

void EmulatorAppIOS::BeginEmulationPauseSession() {
  {
    std::lock_guard<std::mutex> lock(pause_state_mutex_);
    pause_game_running_ = true;
  }
  ScheduleEmulationPauseReconcile();
  // Debug: XENIA_PAUSE_STRESS_MS=N toggles the user pause reason at random
  // 20..N ms intervals until the session ends, logging each cycle.
  if (const char* stress = std::getenv("XENIA_PAUSE_STRESS_MS")) {
    const int max_ms = std::max(40, std::atoi(stress));
    pause_stress_stop_.store(false);
    pause_stress_thread_ = std::thread([this, max_ms]() {
      uint32_t rng = 2463534242u;
      auto next_ms = [&]() {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return 20 + int(rng % uint32_t(max_ms - 19));
      };
      uint64_t cycle = 0;
      while (!pause_stress_stop_.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(next_ms()));
        SetEmulationPaused(ui::IOSWindowedAppContext::EmulationPauseReason::kUser, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(next_ms()));
        SetEmulationPaused(ui::IOSWindowedAppContext::EmulationPauseReason::kUser, false);
        XELOGI("iOS: pause stress cycle {}", cycle++);
      }
    });
  }
}

void EmulatorAppIOS::EndEmulationPauseSession() {
  pause_stress_stop_.store(true);
  if (pause_stress_thread_.joinable()) {
    pause_stress_thread_.join();
  }
  std::shared_ptr<GpuPauseHold> hold;
  {
    std::lock_guard<std::mutex> lock(pause_state_mutex_);
    pause_game_running_ = false;
    hold = gpu_pause_hold_;
  }
  // A shader wait must not outlive its title: the next one would start paused.
  pause_desired_.fetch_and(
      ~static_cast<uint32_t>(ui::IOSWindowedAppContext::EmulationPauseReason::kShaderPreparation),
      std::memory_order_acq_rel);
  shader_wait_boost_requested_.store(false, std::memory_order_release);
  // Free the GPU worker even if the queue is wedged: teardown joins it.
  if (hold) {
    hold->Release();
  }
  ScheduleEmulationPauseReconcile();
  if (!WaitForEmulationPauseQueue(kResumeForTeardownTimeout)) {
    XELOGW("iOS: the pause queue did not drain before title teardown");
  }
}

void EmulatorAppIOS::ApplyCompileThreadBoost() {
  Emulator* emulator = emulator_.get();
  gpu::GraphicsSystem* graphics = emulator ? emulator->graphics_system() : nullptr;
  if (!graphics || !graphics->command_processor() ||
      !g_graphics_is_metal.load(std::memory_order_acquire)) {
    return;
  }
  const bool hot = [NSProcessInfo processInfo].thermalState >= NSProcessInfoThermalStateSerious;
  gpu::metal::MetalGraphicsSystem::SetCompileBoostAllowed(graphics->command_processor(), !hot);
  gpu::metal::MetalGraphicsSystem::SetShaderWaitCompileBoost(
      graphics->command_processor(), shader_wait_boost_requested_.load(std::memory_order_acquire));
}

void EmulatorAppIOS::ArmStopWatchdog() {
  const uint64_t epoch = stop_epoch_.fetch_add(1, std::memory_order_acq_rel) + 1;
  stop_stuck_told_.store(false, std::memory_order_release);
  auto watchdog = stop_watchdog_;
  const int64_t delay_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(kStopWatchdogDelay).count();
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delay_ns),
                 dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
                   std::lock_guard<std::mutex> lock(watchdog->mutex);
                   // |this| is valid while |alive|: OnDestroy clears it under this mutex.
                   if (!watchdog->alive || stop_epoch_.load(std::memory_order_acquire) != epoch ||
                       !game_stop_requested_.load(std::memory_order_acquire) ||
                       !emulator_thread_running_.load(std::memory_order_acquire)) {
                     return;
                   }
                   XELOGW("iOS: stopping the game has taken more than {} s",
                          kStopWatchdogDelay.count());
                   app_context().CallInUIThread([this, watchdog, epoch]() {
                     std::lock_guard<std::mutex> lock(watchdog->mutex);
                     if (!watchdog->alive || stop_epoch_.load(std::memory_order_acquire) != epoch ||
                         !game_stop_requested_.load(std::memory_order_acquire)) {
                       return;
                     }
                     stop_stuck_told_.store(true, std::memory_order_release);
                     static_cast<ui::IOSWindowedAppContext&>(app_context()).NotifyGameStopStuck();
                   });
                 });
}

bool EmulatorAppIOS::RequestGameStop(const char* reason) {
  if (!emulator_ || !emulator_thread_running_.load(std::memory_order_acquire)) {
    game_stop_requested_.store(false, std::memory_order_release);
    return false;
  }
  if (game_stop_requested_.exchange(true, std::memory_order_acq_rel)) {
    XELOGI("iOS: {} already in progress", reason ? reason : "Game stop");
    return true;
  }

  XELOGI("iOS: {} requested", reason ? reason : "Game stop");
  ArmStopWatchdog();
  // The emulator thread owns reset and teardown. Never terminate guest
  // threads or destroy subsystems from a UIKit or guest callback.
  return true;
}

void EmulatorAppIOS::ClearGameplayInputBlockerIfApplied() {
  std::lock_guard<std::mutex> lock(launch_mutex_);
  if (!gameplay_input_blocker_applied_.exchange(false, std::memory_order_acq_rel)) {
    return;
  }
  if (emulator_ && emulator_->input_system()) {
    emulator_->input_system()->RemoveUIInputBlocker();
  }
}

void EmulatorAppIOS::ClearPresenterForTitleExit() {
  if (!emulator_ || !emulator_->graphics_system()) {
    return;
  }

  auto* presenter = emulator_->graphics_system()->presenter();
  if (!presenter) {
    return;
  }

  presenter->RefreshGuestOutput(0, 0, 0, 0,
                                [](ui::Presenter::GuestOutputRefreshContext&) { return true; });

  if (!app_context().CallInUIThreadSynchronous(
          [presenter]() { presenter->PaintFromUIThread(true); })) {
    XELOGW("iOS: failed to clear presenter output before title teardown");
    return;
  }
}

void EmulatorAppIOS::StartEmulatorThread(std::filesystem::path game_path, bool require_cpu_backend,
                                         LaunchExtras extras) {
  {
    std::lock_guard<std::mutex> lock(launch_mutex_);
    pending_worker_launch_.emplace(std::move(game_path), require_cpu_backend, std::move(extras));
    game_stop_requested_.store(false, std::memory_order_release);
    emulator_thread_running_.store(true, std::memory_order_release);
  }
  if (!emulator_thread_.joinable()) {
    worker_running_.store(true, std::memory_order_release);
    emulator_thread_ = std::thread([this]() {
      // SDL setup, title reset and final destruction stay on one host thread.
      while (true) {
        std::tuple<std::filesystem::path, bool, LaunchExtras> launch;
        {
          std::unique_lock<std::mutex> lock(launch_mutex_);
          launch_condition_.wait(lock, [this]() {
            return shutting_down_.load(std::memory_order_acquire) ||
                   pending_worker_launch_.has_value();
          });
          if (shutting_down_.load(std::memory_order_acquire)) {
            break;
          }
          launch = std::move(*pending_worker_launch_);
          pending_worker_launch_.reset();
        }
        EmulatorThread(std::get<0>(launch), std::get<1>(launch), std::get<2>(launch));
        emulator_thread_running_.store(false, std::memory_order_release);
        game_stop_requested_.store(false, std::memory_order_release);
        app_context().CallInUIThread([this]() { StartQueuedLaunchIfIdle(); });
      }
      if (emulator_ && !emulator_->kernel_state()) {
        // ShutdownForExit left memory and generated code to the end of the process.
        (void)emulator_.release();
      }
      emulator_.reset();
      worker_running_.store(false, std::memory_order_release);
    });
  }
  launch_condition_.notify_one();
}

void EmulatorAppIOS::StartQueuedLaunchIfIdle() {
  if (shutting_down_.load(std::memory_order_acquire) ||
      emulator_thread_running_.load(std::memory_order_acquire)) {
    return;
  }

  std::optional<std::filesystem::path> queued_path;
  LaunchExtras queued_extras;
  {
    std::lock_guard<std::mutex> lock(launch_mutex_);
    if (title_update_install_in_progress_) {
      return;
    }
    if (!queued_launch_path_.has_value()) {
      return;
    }
    queued_path = std::move(queued_launch_path_);
    queued_launch_path_.reset();
    queued_extras = std::exchange(queued_launch_extras_, {});
  }

  if (!queued_path.has_value() || queued_path->empty()) {
    return;
  }

  XELOGI("iOS: Starting queued game launch: {}", xe::strip_pii(xe::path_to_utf8(*queued_path)));
  @autoreleasepool {
    [[NSNotificationCenter defaultCenter]
        postNotificationName:XeniaIOSTitleWillStartNotification
                      object:nil
                    userInfo:@{
                      XeniaIOSTitlePathKey :
                              [NSString stringWithUTF8String:xe::path_to_utf8(*queued_path).c_str()]
                          ?: @""
                    }];
  }
  StartEmulatorThread(std::move(*queued_path), true, std::move(queued_extras));
}

void EmulatorAppIOS::OnDestroy() {
  XELOGI("iOS: EmulatorAppIOS::OnDestroy invoked");
  shutting_down_.store(true, std::memory_order_release);
  if (copy_patch_checks_) {
    // No check starts from here on; one already reading finishes or is left behind.
    copy_patch_checks_->stopping = true;
  }
  // Stopping a game can hang (a guest thread that never exits, a wait on a thread that is
  // itself stuck). What the game saved is on disk or being written by now, so when teardown
  // has not finished before iOS's termination limit, log where it was and leave.
  struct TeardownState {
    std::atomic<const char*> stage{"start"};
    std::atomic<bool> done{false};
  };
  auto teardown = std::make_shared<TeardownState>();
  xe_ios_exit_after(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::nanoseconds(kTeardownDeadlineNs)),
      [teardown]() { return teardown->done.load(std::memory_order_acquire); },
      [teardown]() {
        XELOGE("iOS: teardown still running after {} s (stage: {}); exiting",
               kTeardownDeadlineNs / 1000000000, teardown->stage.load());
      });
  {
    // Delayed stop-watchdog blocks stop touching |this| from here on.
    std::lock_guard<std::mutex> lock(stop_watchdog_->mutex);
    stop_watchdog_->alive = false;
  }
  auto& ios_context = static_cast<ui::IOSWindowedAppContext&>(app_context());
  ios_context.set_emulation_pause_callback({});
  xe_ios_set_shader_wait_handler(nil);
  if (thermal_observer_) {
    [[NSNotificationCenter defaultCenter] removeObserver:thermal_observer_];
    [thermal_observer_ release];
    thermal_observer_ = nil;
  }
  ios_context.set_live_settings_apply_callback({});
  ios_context.set_emulation_pause_settled_callback({});
  ios_context.set_game_launch_failed_callback({});
  ios_context.set_game_stop_stuck_callback({});
  ios_context.set_guest_display_refresh_cap_getter({});
  ios_context.set_guest_display_refresh_cap_setter({});
  ios_context.set_present_letterbox_getter({});
  ios_context.set_present_letterbox_setter({});
  ios_context.set_guest_display_aspect_ratio_callback({});
  ios_context.set_screen_fill_available_callback({});
  ios_context.set_frame_rate_limit_callbacks({}, {});
  ios_context.set_picture_callbacks({}, {});
  ios_context.set_upscaling_callbacks({}, {}, {}, {});
  ios_context.set_frame_trace_callback({});
  SetGpuLabReplayRunner({});
  ios_context.set_large_guest_frame_callback({});
  {
    std::lock_guard<std::mutex> lock(launch_mutex_);
    queued_launch_path_.reset();
  }
  if (emulator_thread_.joinable()) {
    teardown->stage.store("stopping the game", std::memory_order_release);
    RequestGameStop("OnDestroy");
    launch_condition_.notify_one();
    // Presenter destruction must run on UIKit's thread. Service Edge's UI
    // queue while the worker finishes instead of joining with it blocked.
    while (worker_running_.load(std::memory_order_acquire)) {
      app_context().ExecutePendingFunctionsFromUIThread();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    teardown->stage.store("joining the emulator thread", std::memory_order_release);
    emulator_thread_.join();
    app_context().ExecutePendingFunctionsFromUIThread();
  }
  teardown->stage.store("releasing the pause queue", std::memory_order_release);
  if (pause_queue_) {
    // The game is gone, so this returns at once; the bound is for safety.
    WaitForEmulationPauseQueue(std::chrono::milliseconds(2000));
    dispatch_release(pause_queue_);
    pause_queue_ = nullptr;
  }
  xe_ios_idle_timer_release(@"game");
  if (emulator_) {
    xe_ios_session_stats_note_halted_faults(emulator_->halted_fault_count());
  }
  xe_ios_session_note_game_running(NO);
  teardown->stage.store("destroying the emulator", std::memory_order_release);
  emulator_.reset();
  teardown->stage.store("destroying the window", std::memory_order_release);
  window_.reset();
  teardown->done.store(true, std::memory_order_release);
}

void EmulatorAppIOS::EmulatorThread(const std::filesystem::path& game_path,
                                    bool require_cpu_backend, const LaunchExtras& extras) {
  xe::threading::set_name("Emulator Thread");
  const qos_class_t qos =
      cvars::ios_emulator_thread_user_initiated_qos ? QOS_CLASS_USER_INITIATED : QOS_CLASS_DEFAULT;
  pthread_set_qos_class_self_np(qos, 0);
  const bool launched_with_game = !game_path.empty();
  if (extras.replay) {
    // The replay brings up an emulator of its own; this one's kernel and
    // graphics go first, and profile services come back on demand.
    if (emulator_initialized_.load(std::memory_order_acquire)) {
      static_cast<ui::IOSWindowedAppContext&>(app_context()).SetProfileServicesReady(false);
      emulator_->Shutdown();
      emulator_initialized_.store(false, std::memory_order_release);
      emulator_cpu_initialized_.store(false, std::memory_order_release);
      subsystems_ready_ = false;
    }
    gpu_lab_replay_running_.store(true, std::memory_order_release);
    extras.replay();
    gpu_lab_replay_running_.store(false, std::memory_order_release);
    return;
  }
  if (launched_with_game) {
    ApplyGpuLabSettings();
  }

  // The launch screen follows the launch from here to the game's first frame.
  struct LaunchStatusScope {
    bool open = false;
    ~LaunchStatusScope() {
      if (open) {
        ui::ios::EndLaunchStatus();
      }
    }
  } launch_status;
  // Whatever the last launch ran on, this one starts from the system software
  // games use.
  ClearDashboardSystemVersion();
  if (launched_with_game) {
    ui::ios::BeginLaunchStatus();
    launch_status.open = true;
    XELOGI("iOS: Loading game config for: {}", xe::strip_pii(xe::path_to_utf8(game_path)));
    config::LoadGameConfigForFile(game_path);
    ApplyDashboardSystemVersion(game_path);
    app_context().CallInUIThread([this]() {
      ApplyGuestDisplayRefreshCapToWindowFromUIThread(cvars::guest_display_refresh_cap);
    });
  }

  // Keeps the screen awake while a game runs: controller input doesn't reset
  // the idle timer. Released on every way out of this function.
  struct IdleTimerHold {
    bool held = false;
    ~IdleTimerHold() {
      if (held) {
        xe_ios_idle_timer_release(@"game");
      }
    }
  } idle_timer_hold;
  if (launched_with_game) {
    xe_ios_idle_timer_hold(@"game");
    idle_timer_hold.held = true;
  }

  bool game_exit_notified = false;
  // |failure_reason|, when given, is a short user-facing sentence (no host paths)
  // shown by the UI before it returns to the library.
  auto notify_game_exited = [this, &game_exit_notified](const char* failure_reason = nullptr) {
    if (emulator_) {
      xe_ios_session_stats_note_halted_faults(emulator_->halted_fault_count());
    }
    xe_ios_session_note_game_running(NO);
    if (game_exit_notified) {
      return;
    }
    game_exit_notified = true;
    std::string reason = failure_reason ? failure_reason : "";
    app_context().CallInUIThread([this, reason]() {
      auto& ios_context = static_cast<ui::IOSWindowedAppContext&>(app_context());
      // A pause left on by the game that just ended must not pause the next one.
      SetEmulationPaused(ui::IOSWindowedAppContext::EmulationPauseReason::kUser, false);
      // The exit first: it shows the library and dismisses sheets, which would take the alert
      // with them.
      ios_context.NotifyGameExited();
      if (!reason.empty()) {
        ios_context.NotifyGameLaunchFailed(reason);
      }
    });
  };

  struct ScopeExit {
    std::function<void()> fn;
    ~ScopeExit() {
      if (fn) {
        fn();
      }
    }
  } notify_exit{[this, launched_with_game, &notify_game_exited]() {
    if (!launched_with_game) {
      return;
    }
    {
      std::lock_guard<std::mutex> lock(launch_mutex_);
      // An empty path asked for the emulator without a game, and the queue
      // starts nothing for it: the UI would wait on "Stopping game..." for a
      // launch that never comes.
      if (queued_launch_path_.has_value() && !queued_launch_path_->empty()) {
        XELOGI("iOS: keeping game UI active for queued launch");
        return;
      }
    }
    notify_game_exited();
  }};

  // The worker owns the CPU. Only change backends after the previous title
  // has finished, including when JIT was enabled during interpreter play.
  const bool initialized = emulator_initialized_.load(std::memory_order_acquire);
  const bool has_cpu = initialized && emulator_cpu_initialized_.load(std::memory_order_acquire);
  const bool interpreting = has_cpu && emulator_->processor()->backend()->name() == "interp";
  const bool use_interpreter =
      require_cpu_backend &&
      (cvars::cpu == "interp" || extras.use_interpreter.value_or(interpreting));
  if (!initialized || (require_cpu_backend && (!has_cpu || interpreting != use_interpreter))) {
    if (initialized) {
      XELOGI("iOS: Reinitializing emulator for game mode");
      static_cast<ui::IOSWindowedAppContext&>(app_context()).SetProfileServicesReady(false);
      emulator_->Shutdown();
      subsystems_ready_ = false;
    }

    // Edge selects NullBackend for an unknown CPU when a backend isn't
    // required. Profile browsing must not allocate JIT memory.
    const std::string saved_cpu = cvars::cpu;
    if (!require_cpu_backend) {
      cvars::cpu = "none";
    }
    X_STATUS setup_result =
        emulator_->Setup(window_.get(),
                         nullptr,  // No ImGui drawer on iOS for now.
                         require_cpu_backend, require_cpu_backend ? CreateAudioSystem : nullptr,
                         require_cpu_backend ? CreateGraphicsSystem : nullptr,
                         require_cpu_backend ? CreateInputDrivers : nullptr, use_interpreter);
    cvars::cpu = saved_cpu;

    if (XFAILED(setup_result)) {
      XELOGE("iOS: Emulator::Setup failed with status {:08X}", setup_result);
      emulator_initialized_.store(false, std::memory_order_release);
      emulator_cpu_initialized_.store(false, std::memory_order_release);
      static_cast<ui::IOSWindowedAppContext&>(app_context()).SetProfileServicesReady(false);
      if (launched_with_game) {
        notify_game_exited(!use_interpreter && cpu::backend::IOSJitMemory::MappingRefused()
                               ? kJitRefusedMessage
                               : kEmulatorSetupFailedMessage);
      }
      return;
    }

    emulator_->MountStandardDrives();

    emulator_initialized_.store(true, std::memory_order_release);
    emulator_cpu_initialized_.store(require_cpu_backend, std::memory_order_release);
    static_cast<ui::IOSWindowedAppContext&>(app_context()).SetProfileServicesReady(true);
    XELOGI("iOS: Emulator setup complete");

    if (!launched_with_game) {
      app_context().CallInUIThread([this]() {
        auto& ios_context = static_cast<ui::IOSWindowedAppContext&>(app_context());
        ios_context.NotifyProfileServicesReady();
      });
    }
  }

  if (require_cpu_backend && !subsystems_ready_) {
    X_STATUS subsystem_result = emulator_->SetupSubsystems();
    if (XFAILED(subsystem_result)) {
      XELOGE("iOS: Emulator::SetupSubsystems failed with status {:08X}", subsystem_result);
      emulator_initialized_.store(false, std::memory_order_release);
      emulator_cpu_initialized_.store(false, std::memory_order_release);
      static_cast<ui::IOSWindowedAppContext&>(app_context()).SetProfileServicesReady(false);
      if (launched_with_game) {
        notify_game_exited(kSubsystemSetupFailedMessage);
      }
      return;
    }
    emulator_->MountStandardDrives();
    if (emulator_->input_system()) {
      if (gameplay_input_blocked_.load(std::memory_order_acquire)) {
        if (!gameplay_input_blocker_applied_.exchange(true, std::memory_order_acq_rel)) {
          emulator_->input_system()->AddUIInputBlocker();
        }
      } else if (gameplay_input_blocker_applied_.exchange(false, std::memory_order_acq_rel)) {
        emulator_->input_system()->RemoveUIInputBlocker();
      }
    }
    if (auto* fs = emulator_->file_system()) {
      std::string cache_target;
      if (fs->FindSymbolicLink("cache:", cache_target)) {
        XELOGI("iOS: cache: mounted to {}", xe::strip_pii(cache_target));
      } else {
        XELOGW("iOS: cache: mount missing after MountStandardDrives");
      }
    }

    auto* graphics_system = emulator_->graphics_system();
    auto* presenter = graphics_system ? graphics_system->presenter() : nullptr;
    if (presenter && !app_context().CallInUIThreadSynchronous([this, presenter]() {
          if (window_) {
            window_->SetPresenter(presenter);
          }
        })) {
      XELOGE("iOS: Failed to attach presenter to display window");
      emulator_initialized_.store(false, std::memory_order_release);
      emulator_cpu_initialized_.store(false, std::memory_order_release);
      static_cast<ui::IOSWindowedAppContext&>(app_context()).SetProfileServicesReady(false);
      if (launched_with_game) {
        notify_game_exited(kPresenterAttachFailedMessage);
      }
      return;
    }

    subsystems_ready_ = true;
  }

  if (!game_path.empty()) {
    auto abs_path = std::filesystem::absolute(game_path);
    XELOGI("iOS: Launching game: {}", xe::strip_pii(xe::path_to_utf8(abs_path)));
    ApplyAntiAliasing();

    {
      auto xam = emulator_->kernel_state()->GetKernelModule<kernel::xam::XamModule>("xam.xex");
      if (xam) {
        auto& loader_data = xam->loader_data();
        loader_data.host_path = xe::path_to_utf8(abs_path);
        loader_data.package_path = extras.package;
        loader_data.launch_data_present = false;
        loader_data.launch_flags = 0;
        loader_data.launch_data.clear();
        if (cvars::launch_flags != 0 || !cvars::launch_data.empty()) {
          loader_data.launch_data_present = true;
          loader_data.launch_flags = cvars::launch_flags;
          const std::string& hex = cvars::launch_data;
          for (size_t i = 0; i + 1 < hex.length(); i += 2) {
            std::string byte_str = hex.substr(i, 2);
            uint8_t byte = static_cast<uint8_t>(std::stoul(byte_str, nullptr, 16));
            loader_data.launch_data.push_back(byte);
          }
        }
      }
    }

    // Also stops controller rumble the title left running.
    auto reset_title_input = [this]() {
      if (emulator_->input_system()) {
        emulator_->input_system()->ResetKeystrokes();
      }
    };
    auto teardown_title_session = [this, &reset_title_input]() {
      // Stop the motors as soon as the user leaves the game.
      reset_title_input();
      // Faults that halted a guest thread leave the game running, so the
      // session would not otherwise show them.
      xe_ios_session_stats_note_halted_faults(emulator_->halted_fault_count());
      xe_ios_session_note_game_running(NO);
      // Resume first: ResetTitle joins the GPU worker and terminates guest
      // threads, and neither can finish while held at a pause point.
      EndEmulationPauseSession();
      ClearGameplayInputBlockerIfApplied();
      ClearPresenterForTitleExit();

      static_cast<ui::IOSWindowedAppContext&>(app_context()).SetProfileServicesReady(false);
      if (shutting_down_.load(std::memory_order_acquire)) {
        // No next title needs a kernel, and iOS gives a quitting app little time.
        emulator_->ShutdownForExit();
        return;
      }
      // Edge stops the GPU worker, scheduler and guest threads in order.
      // Retain its freshly reset kernel and input drivers for the next title.
      emulator_->ResetTitle();
      // Resumed guest threads may have restarted rumble before ResetTitle
      // terminated them; none are left to do it again now.
      reset_title_input();
      emulator_initialized_.store(true, std::memory_order_release);
      emulator_cpu_initialized_.store(true, std::memory_order_release);
      subsystems_ready_ = false;
      static_cast<ui::IOSWindowedAppContext&>(app_context()).SetProfileServicesReady(true);
    };

    // The CPU preference may still be "any" after an automatic fallback.
    ui::ios_session_cpu.store(ui::SessionCPUForBackend(emulator_->processor()->backend()->name()),
                              std::memory_order_release);
    xe_ios_session_note_game_running(YES);
    // Pauses (a covered or backgrounded scene) apply from here on, not only once the title is up:
    // LaunchPath starts the guest threads and the GPU.
    BeginEmulationPauseSession();
    // The dashboard lists the library as its games.
    emulator_->SetLibraryTitles(xe::ui::IOSDashboardLibraryTitles());
    if (boot_animation_pending_.exchange(false, std::memory_order_acq_rel)) {
      emulator_->RequestBootAnimation();
    }
    ui::ios::SetLaunchStage(ui::ios::LaunchStage::kLoading);
    // ResetTitle emptied the drive, which XeFu's original Xbox game needs kept.
    if (!extras.xbox_disc.empty()) {
      emulator_->InsertXboxGame(extras.xbox_disc);
    }
    X_STATUS launch_result = emulator_->LaunchPath(abs_path, extras.package);
    cvars::launch_module = "";
    cvars::launch_flags = 0;
    cvars::launch_data = "";
    if (XFAILED(launch_result)) {
#if XE_PLATFORM_IOS
      const bool launch_interrupted_by_title_stop =
          game_stop_requested_.load(std::memory_order_acquire);
      if (launch_result == X_STATUS_PROCESS_IS_TERMINATING || launch_interrupted_by_title_stop) {
        XELOGI("iOS: Game launch interrupted by title stop; running title-exit "
               "teardown");
        teardown_title_session();
        return;
      }
#endif  // XE_PLATFORM_IOS
      XELOGE("iOS: Failed to launch game: {:08X}", launch_result);
      EndEmulationPauseSession();
      // An original Xbox game that found no Xbox emulator to run through.
      if (!emulator_->TakeMissingXeFuFile().empty()) {
        notify_game_exited(kXboxEmulatorMissingMessage);
        return;
      }
      notify_game_exited(LaunchFailureMessage(launch_result).c_str());
      return;
    }

    XELOGI("iOS: Game launched successfully");
    // A shader wait that began before the GPU existed.
    ApplyCompileThreadBoost();
    if (g_graphics_is_metal.load(std::memory_order_acquire)) {
      // Until the first frame, which only the Metal backend reports.
      ui::ios::SetLaunchStage(ui::ios::LaunchStage::kStarting);
    } else {
      ui::ios::EndLaunchStatus();
    }
    // Hold the main thread object while waiting. Both user stop requests and
    // guest dashboard requests are serviced here, on a non-guest thread.
    auto main_thread = emulator_->kernel_state()->GetThreadByID(emulator_->main_thread_id());
    auto* metal = g_graphics_is_metal.load(std::memory_order_acquire)
                      ? static_cast<gpu::metal::MetalGraphicsSystem*>(emulator_->graphics_system())
                      : nullptr;
    bool access_revoked = false;
    while (main_thread && !game_stop_requested_.load(std::memory_order_acquire)) {
      if (metal && metal->access_revoked()) {
        access_revoked = true;
        RequestGameStop("Metal access revoked");
        break;
      }
      const auto result =
          xe::threading::Wait(main_thread->wait_handle(), false, std::chrono::milliseconds(50));
      if (result == xe::threading::WaitResult::kSuccess ||
          result == xe::threading::WaitResult::kFailed) {
        break;
      }
    }
    main_thread.reset();
    XELOGI("iOS: Game execution finished (exit wait completed)");

    teardown_title_session();
    if (access_revoked) {
      notify_game_exited(
          "The system stopped GPU access. Quit and reopen XeniOS before trying again.");
    }
  }
}

std::unique_ptr<apu::AudioSystem> EmulatorAppIOS::CreateAudioSystem(cpu::Processor* processor) {
  apu::voice::SetVoiceDeviceFactory(apu::voice::CreateAppleVoiceDevice);
  // Party voice's Opus.
  apu::voice::SetVoiceCodecFactory(apu::voice::AppleOpusCodecFactory());
  const std::string apu_name = cvars::apu;
  if (apu_name == "phase") {
    XELOGI("Audio backend: PHASE (spatial) selected via --apu/apu cvar");
    return std::make_unique<apu::phase::PHASEAudioSystem>(processor);
  }
  if (apu_name == "nop") {
    XELOGI("Audio backend: NOP selected via --apu/apu cvar");
    return std::make_unique<apu::nop::NopAudioSystem>(processor);
  }
  if (apu_name != "sdl") {
    XELOGW("Unknown iOS audio backend '{}'; falling back to SDL", apu_name);
  } else {
    XELOGI("Audio backend: SDL selected via --apu/apu cvar");
  }
  return std::make_unique<apu::sdl::SDLAudioSystem>(processor);
}

std::unique_ptr<gpu::GraphicsSystem> EmulatorAppIOS::CreateGraphicsSystem() {
  const std::string gpu_implementation_name = cvars::gpu;
#if defined(XE_IOS_MOLTENVK_ENABLED)
  if (gpu_implementation_name == "vulkan") {
    g_graphics_is_metal.store(false, std::memory_order_release);
    return std::make_unique<gpu::vulkan::VulkanGraphicsSystem>();
  }
#endif
  g_graphics_is_metal.store(true, std::memory_order_release);
  if (gpu_implementation_name != "metal") {
    XELOGW("iOS: unsupported GPU backend '{}', falling back to Metal", gpu_implementation_name);
  }
  return std::make_unique<gpu::metal::MetalGraphicsSystem>();
}

std::vector<std::unique_ptr<hid::InputDriver>> EmulatorAppIOS::CreateInputDrivers(
    ui::Window* window) {
  std::vector<std::unique_ptr<hid::InputDriver>> drivers;

  auto touch_driver = xe::hid::touch::Create(window, kZOrderHidInput);
  if (touch_driver && XSUCCEEDED(touch_driver->Setup())) {
    drivers.emplace_back(std::move(touch_driver));
  } else {
    XELOGW("iOS: Touch input driver setup failed");
  }

  // A hardware keyboard as a controller, with the upstream driver's default bindings.
  auto keyboard_driver = std::make_unique<HardwareKeyboardInputDriver>(window, kZOrderHidInput);
  if (XSUCCEEDED(keyboard_driver->Setup())) {
    drivers.emplace_back(std::move(keyboard_driver));
  } else {
    XELOGW("iOS: Keyboard input driver setup failed");
  }

  if (drivers.empty()) {
    drivers.emplace_back(xe::hid::nop::Create(window, kZOrderHidInput));
  }
  return drivers;
}

}  // namespace app
}  // namespace xe

XE_DEFINE_WINDOWED_APP(xenia, xe::app::EmulatorAppIOS::Create);
