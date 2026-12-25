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

#include "xenia/apu/audio_system.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/test_module.h"
#include "xenia/cpu/testing/util.h"
#include "xenia/emulator.h"
#include "xenia/gpu/graphics_system.h"
#include "xenia/hid/input_driver.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_threading.h"
#include "xenia/kernel/xthread.h"

using namespace xe;
using namespace xe::kernel;

// A thread that is terminated while one of its APCs runs doesn't start the
// next one.
TEST_CASE("TERMINATED_THREADS_RUN_NO_MORE_APCS", "[kernel]") {
  const auto root =
      std::filesystem::temp_directory_path() / "xenia-terminated-apc-test";
  std::filesystem::create_directories(root);
  constexpr uint32_t kApcs = 0x80000000;
  struct {
    std::atomic<bool> in_first{false}, terminated{false}, second_ran{false},
        returned{false};
  } state;
  {
    Emulator emulator("", root, root, root);
    REQUIRE(emulator.Setup(nullptr, nullptr, true, nullptr, nullptr, nullptr,
                           false) == X_STATUS_SUCCESS);
    auto* kernel = emulator.kernel_state();
    auto* processor = emulator.processor();
    // Without a safepoint, so that only the end of the APC can notice.
    cpu::Function* first = processor->DefineBuiltin(
        "FirstApc",
        [](cpu::ppc::PPCContext*, void* arg, void*) {
          auto* s = static_cast<decltype(state)*>(arg);
          s->in_first = true;
          while (!s->terminated) {
          }
        },
        &state, nullptr);
    cpu::Function* second = processor->DefineBuiltin(
        "SecondApc",
        [](cpu::ppc::PPCContext*, void* arg, void*) {
          static_cast<decltype(state)*>(arg)->second_ran = true;
        },
        &state, nullptr);
    // APCs are guest functions.
    for (uint32_t i = 0; i < 2; i++) {
      cpu::Function* builtin = i ? second : first;
      processor->AddModule(std::make_unique<cpu::TestModule>(
          processor, "Apc",
          [i](uint32_t address) { return address == kApcs + i * 0x100; },
          [builtin](cpu::hir::HIRBuilder& b) {
            b.CallExtern(builtin);
            b.Return();
            return true;
          },
          true));
    }
    processor->backend()->CommitExecutableRange(kApcs, kApcs + 0x200);
    XThread* self = nullptr;
    auto thread = object_ref<XHostThread>(new XHostThread(
        kernel, 128 * 1024, 0,
        [&]() {
          self->EnqueueApc(kApcs, 0, 0, 0);
          self->EnqueueApc(kApcs + 0x100, 0, 0, 0);
          xboxkrnl::xeProcessUserApcs(self->thread_state()->context());
          state.returned = true;
          return 0;
        },
        kernel->GetSystemProcess(), true));
    self = thread.get();
    REQUIRE(thread->Create() == X_STATUS_SUCCESS);
    const auto start = std::chrono::steady_clock::now();
    while (!state.in_first &&
           std::chrono::steady_clock::now() - start < std::chrono::seconds(5)) {
      threading::Sleep(std::chrono::milliseconds(1));
    }
    REQUIRE(state.in_first);
    thread->Terminate(0);
    state.terminated = true;
    threading::Sleep(std::chrono::milliseconds(300));
    CHECK_FALSE(state.second_ran);
    CHECK_FALSE(state.returned);
  }
  std::filesystem::remove_all(root);
}
