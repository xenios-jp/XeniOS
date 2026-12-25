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
#include <functional>
#include <iterator>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/base/threading.h"
#include "xenia/cpu/export_resolver.h"
#include "xenia/emulator.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/util/object_table.h"
#include "xenia/kernel/xam/xam_ordinals.h"
#include "xenia/kernel/xevent.h"
#include "xenia/kernel/xthread.h"

namespace xe {
namespace kernel {
namespace test {

namespace {

constexpr uint32_t kTaskAddress = 0x80010000;

// What the task and the test tell each other.
struct Message {
  xe::be<uint32_t> go;
  xe::be<uint32_t> started;
  xe::be<uint32_t> done;
};

// An executable whose only function is the task.
std::vector<uint8_t> MakeExecutable() {
  constexpr uint32_t kCodeOffset = 0x54, kCodeSize = 32;
  const uint32_t words[] = {
      // clang-format off
      0x7F454C46, 0x01020100, 0, 0,                 // 32-bit big-endian ELF
      0x00020014, 1, kTaskAddress, 0x34,            // PowerPC executable
      0, 0, 0x00340020, 0x00010000, 0,              // one program header
      1, kCodeOffset, kTaskAddress, 0,              // to load
      kCodeSize, kCodeSize, 5, 0x10000,             // readable, executable
      0x38800001,                                   //   li r4, 1
      0x90830004,                                   //   stw r4, 4(r3)
      0x80A30000,                                   // 1: lwz r5, 0(r3)
      0x2C050000,                                   //   cmpwi r5, 0
      0x4182FFF8,                                   //   beq 1b
      0x90830008,                                   //   stw r4, 8(r3)
      0x38600000,                                   //   li r3, 0
      0x4E800020,                                   //   blr
      // clang-format on
  };
  std::vector<uint8_t> file(sizeof(words));
  for (size_t i = 0; i < std::size(words); ++i) {
    xe::store_and_swap<uint32_t>(&file[i * 4], words[i]);
  }
  return file;
}

bool WaitUntil(const std::function<bool()>& condition) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!condition()) {
    if (std::chrono::steady_clock::now() > end) {
      return false;
    }
    std::atomic_thread_fence(std::memory_order_seq_cst);
    xe::threading::MaybeYield();
  }
  return true;
}

enum Close { kAtOnce, kOnceStarted, kNever };

struct Result {
  uint32_t scheduled = X_STATUS_UNSUCCESSFUL;
  bool names_a_thread = false;
  uint32_t closed = 0;
  size_t events_lost = 0;
  bool finished = false;
  bool handle_gone = false;
};

}  // namespace

TEST_CASE("A scheduled task's handle is its caller's own", "[xam_task]") {
  const auto root = std::filesystem::temp_directory_path() / "xenia-task-test";
  Result results[3];
  {
    Emulator emulator("", root / "storage", root / "content", root / "cache");
    REQUIRE(emulator.Setup(nullptr, nullptr, false, nullptr, nullptr,
                           nullptr) == X_STATUS_SUCCESS);
    auto* kernel_state = emulator.kernel_state();
    auto module = object_ref<UserModule>(new UserModule(kernel_state));
    const auto file = MakeExecutable();
    REQUIRE(module->LoadFromMemory(file.data(), file.size()) ==
            X_STATUS_SUCCESS);
    kernel_state->SetExecutableModule(module);

    auto thread = object_ref<XHostThread>(new XHostThread(
        kernel_state, 128 * 1024, 0,
        [&]() {
          auto* memory = emulator.memory();
          auto* table = kernel_state->object_table();
          auto* context =
              XThread::GetCurrentThread()->thread_state()->context();
          auto call = [&](uint16_t ordinal) {
            emulator.export_resolver()
                ->GetExportByOrdinal("xam.xex", ordinal)
                ->function_data.trampoline(context);
            return uint32_t(context->r[3]);
          };
          // Enough for any small number to be the slot of one of them.
          std::vector<object_ref<XEvent>> events(5000);
          for (auto& event : events) {
            event = object_ref<XEvent>(new XEvent(kernel_state));
            event->Initialize(true, false);
          }
          for (int close = kAtOnce; close <= kNever; ++close) {
            Result& result = results[close];
            const uint32_t message_ptr =
                memory->SystemHeapAlloc(sizeof(Message) + 4);
            auto* message = memory->TranslateVirtual<Message*>(message_ptr);
            *message = {};
            const uint32_t handle_ptr = message_ptr + sizeof(Message);
            context->r[3] = kTaskAddress;
            context->r[4] = message_ptr;
            context->r[5] = 0;
            context->r[6] = handle_ptr;
            result.scheduled = call(ordinals::XamTaskSchedule);
            const X_HANDLE handle = xe::load_and_swap<uint32_t>(
                memory->TranslateVirtual(handle_ptr));
            // The task can't finish before |go|.
            auto task = table->LookupObject<XThread>(handle);
            result.names_a_thread = task.get() != nullptr;
            if (close == kOnceStarted) {
              WaitUntil([&]() { return message->started != 0; });
            }
            if (close != kNever) {
              context->r[3] = handle;
              result.closed = call(ordinals::XamTaskCloseHandle);
            }
            for (const auto& event : events) {
              result.events_lost +=
                  table->LookupObject<XEvent>(event->handle()).get() !=
                  event.get();
            }
            message->go = 1;
            result.finished = WaitUntil([&]() { return message->done != 0; });
            if (close != kNever) {
              result.handle_gone = WaitUntil([&]() {
                return table->LookupObject<XThread>(handle).get() == nullptr;
              });
            }
          }
          return 0;
        },
        kernel_state->GetSystemProcess()));
    REQUIRE(thread->Create() == X_STATUS_SUCCESS);
    thread->Wait(0, 0, 0, nullptr);
    kernel_state->SetExecutableModule(nullptr);
  }
  std::filesystem::remove_all(root);
  for (int close = kAtOnce; close <= kNever; ++close) {
    const Result& result = results[close];
    CAPTURE(close);
    CHECK(result.scheduled == X_STATUS_SUCCESS);
    CHECK(result.names_a_thread);
    CHECK(result.events_lost == 0);
    // It runs on without its handle, which goes with the later of the two.
    CHECK(result.finished);
    if (close != kNever) {
      CHECK(result.closed == 1);
      CHECK(result.handle_gone);
    }
  }
}

}  // namespace test
}  // namespace kernel
}  // namespace xe
