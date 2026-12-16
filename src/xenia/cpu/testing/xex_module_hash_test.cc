/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <memory>

#include "xenia/base/xxhash.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/testing/util.h"
#include "xenia/cpu/testing/xex_fixture.h"
#include "xenia/cpu/xex_module.h"
#include "xenia/memory.h"

using namespace xe;
using namespace xe::cpu;
using xe::cpu::testing::XexFixture;

namespace {

// The image's hash once loaded, worked out on a copy of it.
std::optional<uint64_t> CodeHash(XexHostImage image) {
  return LoadXexHostImageCode(image);
}

uint64_t Xxh3(const std::vector<uint8_t>& data, size_t offset, size_t size) {
  return XXH3_64bits(data.data() + offset, size);
}

std::optional<uint64_t> HashOf(const XexFixture& fixture) {
  const auto image = ReadXexHostImage(fixture.Build());
  REQUIRE(image);
  return CodeHash(*image);
}

}  // namespace

TEST_CASE("The module hash covers the first to the last code page",
          "[xex][module_hash]") {
  XexFixture fixture;
  CHECK(HashOf(fixture) == Xxh3(fixture.image, 0x10000, 0x20000));

  // Data pages between code pages count too.
  fixture.pages = {XEX_SECTION_CODE, XEX_SECTION_DATA, XEX_SECTION_CODE};
  fixture.ResizeImage();
  CHECK(HashOf(fixture) == Xxh3(fixture.image, 0, 0x30000));

  // Resources alone: nothing to hash.
  fixture.pages = {XEX_SECTION_READONLY_DATA, XEX_SECTION_DATA};
  fixture.ResizeImage();
  CHECK_FALSE(HashOf(fixture));
}

TEST_CASE("A page descriptor counts as one page of the heap's size",
          "[xex][module_hash]") {
  // The loader's numbering: a descriptor's own page count isn't used.
  xex2_page_descriptor descriptors[3] = {};
  descriptors[0].value = (3u << 4) | XEX_SECTION_READONLY_DATA;
  descriptors[1].value = (5u << 4) | XEX_SECTION_CODE;
  descriptors[2].value = (2u << 4) | XEX_SECTION_DATA;
  const auto range = GetModuleCodeRange(descriptors, 0x10000);
  REQUIRE(range);
  CHECK(range->offset == 0x10000);
  CHECK(range->size == 0x10000);
  const auto small = GetModuleCodeRange(descriptors, 0x1000);
  REQUIRE(small);
  CHECK(small->offset == 0x1000);
  CHECK(small->size == 0x1000);
}

TEST_CASE("The module hash sees kernel import thunks as the loader writes them",
          "[xex][module_hash]") {
  XexFixture fixture;
  const uint32_t thunk = 0x82010100;
  fixture.PutRecord(thunk, 1, 0x25);
  fixture.imports = {{"xboxkrnl.exe", {thunk}}};
  auto loaded = fixture.image;
  WriteImportSyscallThunk(loaded.data() + 0x10100);
  CHECK(HashOf(fixture) == Xxh3(loaded, 0x10000, 0x20000));
  // The image's code as loaded, for reading it as patches do.
  auto image = ReadXexHostImage(fixture.Build());
  REQUIRE(image);
  CHECK(LoadXexHostImageCode(*image) == HashOf(fixture));
  CHECK(image->data == loaded);

  // A thunk outside the hashed pages changes nothing.
  XexFixture outside;
  outside.PutRecord(0x82030100, 1, 0x25);
  outside.imports = {{"xam.xex", {0x82030100}}};
  CHECK(HashOf(outside) == Xxh3(outside.image, 0x10000, 0x20000));
}

TEST_CASE("The module hash isn't guessed where loading decides it",
          "[xex][module_hash]") {
  // A variable's value comes from the kernel.
  XexFixture variable;
  variable.PutRecord(0x82010200, 0, 0x10);
  variable.imports = {{"xboxkrnl.exe", {0x82010200}}};
  CHECK_FALSE(HashOf(variable));
  // A thunk into another module goes where that module is.
  XexFixture user;
  user.PutRecord(0x82010300, 1, 0x3);
  user.imports = {{"engine.dll", {0x82010300}}};
  CHECK_FALSE(HashOf(user));
  auto image = ReadXexHostImage(user.Build());
  REQUIRE(image);
  const auto before = image->data;
  CHECK_FALSE(LoadXexHostImageCode(*image));
  CHECK(image->data == before);
}

TEST_CASE("Broken headers give no module hash, never a crash",
          "[xex][module_hash]") {
  XexFixture fixture;
  fixture.PutRecord(0x82010100, 1, 0x25);
  fixture.imports = {{"xboxkrnl.exe", {0x82010100}}};
  const auto image = ReadXexHostImage(fixture.Build());
  REQUIRE(image);
  for (size_t size : {size_t(0), size_t(0x18), size_t(0x100), size_t(0x200)}) {
    auto cut = *image;
    cut.headers.resize(std::min(size, cut.headers.size()));
    CHECK_FALSE(CodeHash(cut));
  }
  for (size_t i = 0; i < 0x400; ++i) {
    auto bad = *image;
    bad.headers[i] ^= 0x5A;
    (void)CodeHash(bad);
  }
  auto short_image = *image;
  short_image.data.resize(0x18000);
  CHECK_FALSE(CodeHash(short_image));
}

TEST_CASE("An import library header shorter than its own fields is refused",
          "[xex][module_hash]") {
  XexFixture fixture;
  fixture.PutRecord(0x82010100, 1, 0x25);
  fixture.imports = {{"xboxkrnl.exe", {0x82010100}}};
  const auto image = ReadXexHostImage(fixture.Build());
  REQUIRE(image);
  REQUIRE(CodeHash(*image));
  // The libraries' size, below the 12 bytes of size and string table header,
  // with a string table that runs past the headers.
  size_t at = 0;
  for (size_t entry = 0x18; entry < 0x18 + 8 * 4; entry += 8) {
    if (xe::load_and_swap<uint32_t>(image->headers.data() + entry) ==
        XEX_HEADER_IMPORT_LIBRARIES) {
      at = xe::load_and_swap<uint32_t>(image->headers.data() + entry + 4);
    }
  }
  REQUIRE(at);
  for (uint32_t size : {0u, 4u, 8u, 11u}) {
    auto bad = *image;
    xe::store_and_swap<uint32_t>(bad.headers.data() + at, size);
    xe::store_and_swap<uint32_t>(bad.headers.data() + at + 4, 0x7FFFFFF0);
    CHECK_FALSE(CodeHash(bad));
  }
}

TEST_CASE("An import library header outside the headers is refused",
          "[xex][module_hash]") {
  XexFixture fixture;
  fixture.PutRecord(0x82010100, 1, 0x25);
  fixture.imports = {{"xboxkrnl.exe", {0x82010100}}};
  const auto image = ReadXexHostImage(fixture.Build());
  REQUIRE(image);
  REQUIRE(CodeHash(*image));
  size_t entry_at = 0;
  for (size_t entry = 0x18; entry < 0x18 + 8 * 4; entry += 8) {
    if (xe::load_and_swap<uint32_t>(image->headers.data() + entry) ==
        XEX_HEADER_IMPORT_LIBRARIES) {
      entry_at = entry;
    }
  }
  REQUIRE(entry_at);
  // Listed, but with fewer than its 12 bytes, or none, in the headers: never
  // taken for an executable without imports.
  const uint32_t size = uint32_t(image->headers.size());
  for (uint32_t offset : {size - 11, size - 1, size, size + 4, 0xFFFFFFF0u}) {
    auto bad = *image;
    xe::store_and_swap<uint32_t>(bad.headers.data() + entry_at + 4, offset);
    CHECK_FALSE(CodeHash(bad));
  }
}

TEST_CASE("The module hash of a host image is the loaded module's",
          "[xex][module_hash]") {
  XexFixture fixture;
  const auto xex = fixture.Build();
  const auto host = ReadXexHostImage(xex);
  REQUIRE(host);
  const auto host_hash = CodeHash(*host);
  REQUIRE(host_hash);

  auto memory = std::make_unique<Memory>();
  REQUIRE(memory->Initialize());
  auto processor = std::make_unique<Processor>(memory.get(), nullptr);
  REQUIRE(processor->Setup(xe::cpu::testing::CreateBackend()));
  auto module = std::make_unique<XexModule>(processor.get(), nullptr);
  REQUIRE(module->Load("default.xex", "game:\\default.xex", xex.data(),
                       xex.size()));
  REQUIRE(module->LoadContinue());
  // As UserModule::CalculateHash takes it.
  const BaseHeap* heap = memory->LookupHeap(module->base_address());
  REQUIRE(heap);
  const auto* security = module->xex_security_info();
  const auto range = GetModuleCodeRange(
      {security->page_descriptors, security->page_descriptor_count},
      heap->page_size());
  REQUIRE(range);
  const uint64_t loaded = HashModuleCode(
      {memory->TranslateVirtual(module->base_address() + range->offset),
       range->size});
  CHECK(loaded == *host_hash);
  module->Unload();
}
