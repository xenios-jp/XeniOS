/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/base/platform.h"

#if !XE_PLATFORM_WIN32

#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "third_party/catch/include/catch.hpp"
#include "xenia/config.h"

namespace xe {
namespace test {

TEST_CASE("A game's settings survive an end in the middle of a save",
          "[config]") {
  constexpr uint32_t kTitleId = 0x12345678;
  const auto folder = std::filesystem::temp_directory_path() /
                      ("xenia-config-test-" + std::to_string(getpid()));
  struct RestoreFolder {
    const std::filesystem::path folder = config::config_folder;
    ~RestoreFolder() { config::config_folder = folder; }
  } restore_folder;
  config::config_folder = folder;
  const auto save = [](const char* mode) {
    config::SaveGameConfig(
        kTitleId, toml::table{{"GPU", toml::table{{"occlusion_query", mode}}}});
  };
  const auto read = [&] {
    std::ifstream file(folder / "config" /
                       ("12345678" + config::game_config_suffix));
    return std::string(std::istreambuf_iterator<char>(file), {});
  };
  save("strict");
  const std::string after = read();
  save("fast");
  const std::string before = read();
  REQUIRE(!before.empty());
  REQUIRE(after != before);

  // The system ends the process that writes past the limit, so each round gets
  // one byte further.
  for (size_t limit = 0; limit <= after.size(); ++limit) {
    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (!child) {
      const rlimit size = {limit, limit};
      const rlimit no_core = {0, 0};
      signal(SIGXFSZ, SIG_DFL);
      setrlimit(RLIMIT_CORE, &no_core);
      setrlimit(RLIMIT_FSIZE, &size);
      save("strict");
      _exit(0);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    const bool ended_early = WIFSIGNALED(status) && WTERMSIG(status) == SIGXFSZ;
    CAPTURE(limit);
    REQUIRE(ended_early == (limit < after.size()));
    REQUIRE(read() == (ended_early ? before : after));
  }
  std::filesystem::remove_all(folder);
}

}  // namespace test
}  // namespace xe

#endif  // !XE_PLATFORM_WIN32
