/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Xenia Developers. All rights reserved.                      *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <cstring>
#include <filesystem>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/math.h"
#include "xenia/base/memory.h"
#include "xenia/base/string.h"
#include "xenia/cpu/testing/xex_fixture.h"
#include "xenia/cpu/xex_module.h"
#include "xenia/emulator.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/user_module.h"
#include "xenia/kernel/xam/content_manager.h"
#include "xenia/vfs/devices/host_path_device.h"
#include "xenia/vfs/devices/xcontent_container_device.h"

#include "third_party/catch/include/catch.hpp"

namespace {

using namespace xe;
using kernel::xam::ContentManager;
using kernel::xam::XCONTENT_AGGREGATE_DATA;
namespace fs = std::filesystem;

constexpr uint32_t kTitleId = 0x584111F7;
constexpr uint64_t kXuid = 0xE030000012345678ULL;

const char* const kValidNames[] = {
    "tu00000001_00000000", "tu00000001_00000000 (1)", "Minecraft TU1",
    "0123456789012345678901234567890123456789AB"};
const char* const kInvalidNames[] = {
    "Minecraft - Xbox 360 Edition Update 1 (7CD33B56)",
    "Minecraft - Xbox 360 Edition Update 1 (7CD33B56) (1)",
    "Minecraft TU1, 7CD33B56",
    "Minecraft TU1+",
    "Min\xC3\xA9"
    "craft TU1",
    "Minecraft TU1 "};

using Bytes = std::vector<uint8_t>;

Bytes Text(std::string_view text) { return {text.begin(), text.end()}; }

void Write(const fs::path& path, const Bytes& bytes) {
  fs::create_directories(path.parent_path());
  REQUIRE(xe::filesystem::WriteAllBytes(path, bytes));
}

// An emulator with its content in a folder of its own.
struct Console {
  Console() {
    std::random_device rd;
    root = fs::temp_directory_path() /
           fmt::format("xenia-package-name-test-{}-{}", rd(), rd());
    fs::create_directories(root);
    emulator = std::make_unique<Emulator>("", root / "storage",
                                          root / "content", root / "cache");
    REQUIRE(emulator->Setup(nullptr, nullptr, false, nullptr, nullptr,
                            nullptr) == X_STATUS_SUCCESS);
  }
  ~Console() {
    emulator.reset();
    std::error_code ec;
    fs::remove_all(root, ec);
  }
  kernel::KernelState* kernel() { return emulator->kernel_state(); }
  ContentManager* content() { return kernel()->content_manager(); }
  fs::path Title(XContentType type) const {
    return root / "content" /
           fmt::format("{:016X}",
                       type == XContentType::kSavedGame ? kXuid : 0) /
           fmt::format("{:08X}", kTitleId);
  }
  fs::path Folder(XContentType type) const {
    return Title(type) / fmt::format("{:08X}", uint32_t(type));
  }
  fs::path Headers(XContentType type) const {
    return Title(type) / "Headers" / fmt::format("{:08X}", uint32_t(type));
  }
  // An installed package as 2.4.7 leaves it: a folder, and a header file with
  // the name cut to what fits.
  void Install(XContentType type, const std::string& name, const Bytes& file) {
    Write(Folder(type) / xe::to_path(name) / "default.xexp", file);
    XCONTENT_AGGREGATE_DATA data;
    std::memset(&data, 0, sizeof(data));
    data.device_id = 1;
    data.content_type = type;
    data.title_id = kTitleId;
    data.set_display_name(u"A package");
    data.set_file_name(name);
    Bytes header(sizeof(data) + sizeof(uint32_t), 0x11);
    std::memcpy(header.data(), &data, sizeof(data));
    Write(Headers(type) / xe::to_path(name + ".header"), header);
  }
  std::vector<XCONTENT_AGGREGATE_DATA> List(XContentType type) {
    return content()->ListContent(
        1, type == XContentType::kSavedGame ? kXuid : 0, kTitleId, type);
  }

  fs::path root;
  std::unique_ptr<Emulator> emulator;
};

// The names in |folder|, with the content of the files.
std::set<std::pair<std::string, Bytes>> Tree(const fs::path& folder) {
  std::set<std::pair<std::string, Bytes>> tree;
  std::error_code ec;
  for (const auto& entry : fs::recursive_directory_iterator(folder, ec)) {
    tree.emplace(xe::path_to_utf8(entry.path().lexically_relative(folder)),
                 entry.is_regular_file()
                     ? xe::filesystem::ReadAllBytes(entry.path())
                     : Bytes());
  }
  return tree;
}

}  // namespace

TEST_CASE("A package is installed under a name it can be opened by",
          "[package_name]") {
  Console console;
  Bytes package(
      xe::round_up(sizeof(vfs::XContentContainerHeader), size_t(0x1000)));
  auto& header =
      *reinterpret_cast<vfs::XContentContainerHeader*>(package.data());
  header.content_header.magic = vfs::XContentPackageType::kPirs;
  header.content_metadata.content_type = XContentType::kInstaller;
  header.content_metadata.execution_info.title_id = kTitleId;
  auto installed_name = [&](const std::string& name) {
    const fs::path path = console.root / "in" / xe::to_path(name);
    Write(path, package);
    Emulator::ContentInstallEntry entry{path};
    REQUIRE(console.emulator->ProcessContentPackageHeader(path, entry) ==
            X_STATUS_SUCCESS);
    REQUIRE(entry.header_installation_path_.filename() ==
            entry.data_installation_path_.filename());
    return xe::path_to_utf8(entry.data_installation_path_.filename());
  };
  for (const std::string name : kValidNames) {
    CHECK(installed_name(name) == name);
  }
  std::set<std::string> names;
  for (const std::string name : kInvalidNames) {
    const std::string installed = installed_name(name);
    CHECK(ContentManager::IsValidPackageFileName(installed));
    names.insert(installed);
    CHECK(installed_name(name) == installed);
  }
  CHECK(names.size() == std::size(kInvalidNames));
}

TEST_CASE("Installed packages with invalid names can be opened",
          "[package_name]") {
  Console console;
  for (const auto type : {XContentType::kInstaller, XContentType::kSavedGame,
                          XContentType::kMarketplaceContent}) {
    for (const std::string name : kValidNames) {
      console.Install(type, name, Text(name));
    }
    const auto valid = Tree(console.Title(type));
    REQUIRE(console.List(type).size() == std::size(kValidNames));
    REQUIRE(Tree(console.Title(type)) == valid);

    for (const std::string name : kInvalidNames) {
      console.Install(type, name, Text(name));
      Write(console.Headers(type) / xe::to_path(name + ".xenios-metadata"),
            Text("metadata " + name));
    }
    // What isn't a package stays as it is, and so does a copy or a move under
    // way.
    const fs::path other =
        console.Folder(type) /
        "A file with a long name that isn't a package at all.txt";
    const fs::path part = console.Folder(type) /
                          "A long name of a package that is copied now.part";
    Write(other, Text("no package"));
    Write(part / "default.xexp", Text("half"));
    const fs::path aside =
        console.Folder(type) /
        "0123456789012345678901234567890123456789AB.xenios-migrate";
    Write(aside / "package", Text("aside"));

    const auto listed = console.List(type);
    CHECK(xe::filesystem::ReadAllBytes(other) == Text("no package"));
    CHECK(xe::filesystem::ReadAllBytes(part / "default.xexp") == Text("half"));
    CHECK(xe::filesystem::ReadAllBytes(aside / "package") == Text("aside"));
    fs::remove_all(part);
    fs::remove_all(aside);
    std::set<Bytes> files;
    for (const auto& data : listed) {
      if (data.display_name() != u"A package") {
        continue;  // The copy or the move under way.
      }
      INFO(data.file_name());
      REQUIRE(console.content()->ContentExists(
          type == XContentType::kSavedGame ? kXuid : 0, data));
      const auto file = xe::filesystem::ReadAllBytes(
          console.Folder(type) / xe::to_path(data.file_name()) /
          "default.xexp");
      files.insert(file);
      if (std::ranges::find(kInvalidNames,
                            std::string(file.begin(), file.end())) !=
          std::end(kInvalidNames)) {
        CHECK(xe::filesystem::ReadAllBytes(
                  console.Headers(type) /
                  xe::to_path(data.file_name() + ".xenios-metadata")) ==
              Text("metadata " + std::string(file.begin(), file.end())));
      }
    }
    CHECK(files.size() == std::size(kValidNames) + std::size(kInvalidNames));
    // The next time there is nothing to do.
    const auto after = Tree(console.Title(type));
    console.List(type);
    CHECK(Tree(console.Title(type)) == after);
  }
}

TEST_CASE("A package kept as a file moves with what belongs to it",
          "[package_name]") {
  Console console;
  const auto type = XContentType::kMarketplaceContent;
  const std::string name = kInvalidNames[0];
  const std::string stored = ContentManager::StoredPackageFileName(name);
  const fs::path folder = console.Folder(type);
  Bytes package(sizeof(vfs::XContentContainerHeader));
  std::memcpy(package.data(), "PIRS", 4);
  // Linked from another folder, as the iOS app does.
  Write(console.root / "linked", package);
  fs::create_directories(folder);
  fs::create_symlink(console.root / "linked", folder / name);
  Write(folder / (name + ".xenia-ios-link"), Text("source"));
  Write(folder / (name + ".data") / "Data0000", Text("data"));

  const auto listed = console.List(type);
  REQUIRE(listed.size() == 1);
  CHECK(listed[0].file_name() == stored);
  CHECK(console.content()->ContentExists(0, listed[0]));
  CHECK(Tree(folder) == std::set<std::pair<std::string, Bytes>>{
                            {stored, package},
                            {stored + ".xenia-ios-link", Text("source")},
                            {stored + ".data", {}},
                            {stored + ".data/Data0000", Text("data")}});
  CHECK(fs::is_symlink(folder / stored));
}

TEST_CASE("A header file in the container's layout keeps its data",
          "[package_name]") {
  // As upstream writes it: the package's header, then a save's name or other
  // data.
  const std::string name = kInvalidNames[0];
  const std::string stored = ContentManager::StoredPackageFileName(name);
  Console console;
  for (const auto type : {XContentType::kInstaller, XContentType::kSavedGame}) {
    Bytes file(sizeof(vfs::XContentContainerHeader));
    auto& header =
        *reinterpret_cast<vfs::XContentContainerHeader*>(file.data());
    header.content_header.magic = vfs::XContentPackageType::kPirs;
    header.content_metadata.content_type = type;
    const std::string after = name + std::string(64, 'x');
    file.insert(file.end(), after.begin(), after.end());
    console.Install(type, name, Text("package"));
    Write(console.Headers(type) / (name + ".header"), file);

    const auto listed = console.List(type);
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].file_name() == stored);
    if (type == XContentType::kSavedGame) {
      std::fill_n(file.begin() + sizeof(header), 42, 0);
      std::ranges::copy(stored, file.begin() + sizeof(header));
    }
    CHECK(xe::filesystem::ReadAllBytes(console.Headers(type) /
                                       (stored + ".header")) == file);
  }
}

TEST_CASE("A package never moves over another", "[package_name]") {
  const auto type = XContentType::kInstaller;
  const std::string name = kInvalidNames[0];
  const std::string stored = ContentManager::StoredPackageFileName(name);
  SECTION("The package") {
    Console console;
    console.Install(type, name, Text("old"));
    console.Install(type, stored, Text("new"));
    const auto before = Tree(console.Title(type));
    console.List(type);
    CHECK(Tree(console.Title(type)) == before);
  }
  SECTION("Its header") {
    Console console;
    console.Install(type, name, Text("old"));
    Write(console.Headers(type) / (stored + ".header"), Text("another"));
    const auto before = Tree(console.Title(type));
    console.List(type);
    CHECK(Tree(console.Title(type)) == before);
  }
  SECTION("A move that was stopped goes on") {
    Console console;
    console.Install(type, name, Text("old"));
    fs::rename(console.Headers(type) / (name + ".header"),
               console.Headers(type) / (stored + ".header"));
    console.List(type);
    CHECK(xe::filesystem::ReadAllBytes(console.Folder(type) / stored /
                                       "default.xexp") == Text("old"));
    CHECK_FALSE(fs::exists(console.Folder(type) / name));
    CHECK(fs::exists(console.Headers(type) / (stored + ".header")));
  }
}

TEST_CASE("A package stays whole when it can't be moved", "[package_name]") {
  const auto type = GENERATE(XContentType::kInstaller, XContentType::kSavedGame,
                             XContentType::kMarketplaceContent);
  const std::string name = kInvalidNames[0];
  const std::string stored = ContentManager::StoredPackageFileName(name);
  Console console;
  console.Install(type, name, Text("old"));
  const auto before = Tree(console.Title(type));
  const fs::path header = console.Headers(type) / (name + ".header");
  auto list_without = [&](const fs::path& path, fs::perms perms) {
    const fs::perms all = fs::status(path).permissions();
    fs::permissions(path, perms, fs::perm_options::remove);
    try {
      console.List(type);
    } catch (const fs::filesystem_error&) {
      // Reading a header in a folder that can't be looked into.
    }
    fs::permissions(path, all);
  };
  SECTION("The header file can't be written") {
    list_without(header, fs::perms::owner_write);
    CHECK(Tree(console.Title(type)) == before);
  }
  SECTION("The headers can't be looked at") {
    list_without(console.Headers(type), fs::perms::owner_all);
    CHECK(Tree(console.Title(type)) == before);
  }
  SECTION("The move fails halfway") {
    list_without(console.Folder(type), fs::perms::owner_write);
    CHECK(xe::filesystem::ReadAllBytes(console.Folder(type) / name /
                                       "default.xexp") == Text("old"));
    CHECK(fs::exists(console.Headers(type) / (stored + ".header")));
  }
  bool has_header = true;
  SECTION("There is no header file") {
    fs::remove(header);
    has_header = false;
  }
  // The next time it moves, with its header.
  const auto listed = console.List(type);
  REQUIRE(listed.size() == 1);
  CHECK(listed[0].file_name() == stored);
  CHECK(xe::filesystem::ReadAllBytes(console.Folder(type) / stored /
                                     "default.xexp") == Text("old"));
  CHECK_FALSE(fs::exists(console.Folder(type) / name));
  CHECK_FALSE(fs::exists(header));
  CHECK(fs::exists(console.Headers(type) / (stored + ".header")) == has_header);
}

TEST_CASE("A game started by its path keeps its name", "[package_name]") {
  Console console;
  const auto type = XContentType::kArcadeTitle;
  console.Install(type, kInvalidNames[0], Text("game"));
  const auto before = Tree(console.Title(type));
  console.List(type);
  CHECK(Tree(console.Title(type)) == before);
}

TEST_CASE("A title starts with an update installed under an invalid name",
          "[package_name]") {
  for (const std::string name :
       {kValidNames[0], kInvalidNames[0], kInvalidNames[2], kInvalidNames[5]}) {
    INFO(name);
    Console console;
    cpu::testing::XexFixture game;
    game.title_id = kTitleId;
    game.header_tail = Bytes(16, 0xAA);
    Write(console.root / "game" / "default.xex", game.Build());
    // It clears four bytes of the headers.
    cpu::testing::XexpFixture update;
    update.base_headers = game.Headers();
    update.header_records = {{0, uint32_t(game.kTailOffset), 4, false}};
    update.image_source_size = uint32_t(game.image.size());
    console.Install(XContentType::kInstaller, name, update.Build());

    auto device = std::make_unique<vfs::HostPathDevice>(
        "\\Device\\Game", console.root / "game", true);
    REQUIRE(device->Initialize());
    console.kernel()->file_system()->RegisterDevice(std::move(device));
    console.kernel()->title_mount_path_ = "\\Device\\Game";
    auto module =
        console.kernel()->LoadUserModule("\\Device\\Game\\default.xex");
    REQUIRE(module);
    REQUIRE(console.kernel()->ApplyTitleUpdate(module) == X_STATUS_SUCCESS);
    const auto headers = module->xex_module()->header_data();
    REQUIRE(headers.size() > game.kTailOffset + 8);
    CHECK(headers[game.kTailOffset] == 0);
    CHECK(headers[game.kTailOffset + 4] == 0xAA);
    console.content()->CloseContent("UPDATE");
    console.kernel()->UnloadUserModule(module, false);
  }
}
