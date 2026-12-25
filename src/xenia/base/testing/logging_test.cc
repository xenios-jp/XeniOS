/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"

#include "third_party/catch/include/catch.hpp"

DECLARE_path(log_file);
DECLARE_bool(log_to_stdout);

namespace xe::base::test {

TEST_CASE("FlushLog waits for a line behind one still being logged",
          "[logging]") {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "xenia-base-test-flush.log";
  const auto restart = [](const std::filesystem::path& file, bool to_stdout) {
    ShutdownLogging();
    cvars::log_file = file;
    cvars::log_to_stdout = to_stdout;
    InitializeLogging("xenia-base-tests");
  };
  const std::filesystem::path old_file = cvars::log_file;
  const bool old_to_stdout = cvars::log_to_stdout;
  restart(path, false);

  // Another thread is in the middle of a long line in about every second round.
  const std::string long_line(4000000, 'x');
  std::atomic<bool> go = false;
  std::thread other([&] {
    for (int i = 0; i < 16; ++i) {
      while (!go.exchange(false)) {
      }
      logging::AppendLogLine(LogLevel::Info, 'i', long_line);
    }
  });
  int missing = 0;
  std::streamoff read = 0;
  for (int i = 0; i < 16; ++i) {
    go = true;
    while (go) {
    }
    std::this_thread::sleep_for(std::chrono::microseconds(20));
    const std::string line = "line " + std::to_string(i) + ".";
    logging::AppendLogLine(LogLevel::Info, 'i', line);
    FlushLog();
    std::ifstream file(path, std::ios::binary);
    file.seekg(read);
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    read += std::streamoff(text.size());
    missing += text.find(line) == std::string::npos;
  }
  other.join();
  restart(old_file, old_to_stdout);
  std::filesystem::remove(path);
  CHECK(missing == 0);
}

}  // namespace xe::base::test
