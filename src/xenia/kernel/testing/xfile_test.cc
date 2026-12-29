/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <atomic>
#include <filesystem>
#include <thread>

#include "third_party/catch/include/catch.hpp"

#include "xenia/emulator.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/util/object_table.h"
#include "xenia/kernel/xfile.h"
#include "xenia/vfs/devices/null_device.h"

using namespace xe;
using namespace xe::kernel;

TEST_CASE("A file in the object table is complete", "[xfile]") {
  const auto root = std::filesystem::temp_directory_path() / "xenia-xfile-test";
  std::filesystem::create_directories(root);
  {
    Emulator emulator("", root, root, root);
    REQUIRE(emulator.Setup(nullptr, nullptr, false, nullptr, nullptr,
                           nullptr) == X_STATUS_SUCCESS);
    auto* kernel = emulator.kernel_state();
    vfs::NullDevice device("", {});
    REQUIRE(device.Initialize());
    auto open = [&](uint32_t round) {
      vfs::File* file = nullptr;
      REQUIRE(device.ResolvePath("")->Open(0, &file) == X_STATUS_SUCCESS);
      return object_ref<XFile>(
          new XFile(kernel, file, round % 2, false, false));
    };
    // The first grows the table, all others take the same handle.
    open(0)->ReleaseHandle();
    const X_HANDLE handle = open(0)->handle();
    kernel->object_table()->ReleaseHandle(handle);

    // The reader takes each file as soon as the table has it. Neighbors differ,
    // so what the one before left in memory doesn't pass for a complete file.
    constexpr uint32_t kRounds = 20000;
    std::atomic<bool> seen{false};
    uint32_t incomplete = 0;
    std::thread reader([&] {
      for (uint32_t i = 1; i <= kRounds; ++i) {
        object_ref<XFile> file;
        while (!file) {
          file = kernel->object_table()->LookupObject<XFile>(handle);
        }
        incomplete += file->is_synchronous() != (i % 2);
        file.reset();
        seen = true;
        while (seen) {
        }
      }
    });
    for (uint32_t i = 1; i <= kRounds; ++i) {
      auto file = open(i);
      REQUIRE(file->handle() == handle);
      while (!seen) {
      }
      file->ReleaseHandle();
      file.reset();
      seen = false;
    }
    reader.join();
    CHECK(incomplete == 0);
  }
  std::filesystem::remove_all(root);
}
