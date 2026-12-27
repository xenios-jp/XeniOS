/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/base/byte_order.h"
#include "xenia/base/memory.h"
#include "xenia/base/ring_buffer.h"
#include "xenia/gpu/async_pipeline.h"
#include "xenia/gpu/pass_resolve.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/render_target_cache.h"
#include "xenia/gpu/shader.h"
#include "xenia/gpu/xenos.h"
#include "xenia/memory.h"

namespace xe {
namespace gpu {
namespace test {

using namespace xe::gpu::xenos;

// Render targets without host objects.
class StandInRenderTargetCache : public RenderTargetCache {
 public:
  StandInRenderTargetCache(const RegisterFile& regs, const Memory& memory)
      : RenderTargetCache(regs, memory, nullptr, 1, 1) {
    InitializeCommon();
  }
  Path GetPath() const override { return Path::kHostRenderTargets; }

 protected:
  bool IsGammaFormatHostStorageSeparate() const override { return false; }
  uint32_t GetMaxRenderTargetWidth() const override { return 8192; }
  uint32_t GetMaxRenderTargetHeight() const override { return 8192; }
  RenderTarget* CreateRenderTarget(RenderTargetKey key) override {
    class HostlessRenderTarget : public RenderTarget {
     public:
      HostlessRenderTarget(RenderTargetKey key) : RenderTarget(key) {}
    };
    return new HostlessRenderTarget(key);
  }
  bool IsHostDepthEncodingDifferent(
      xenos::DepthRenderTargetFormat format) const override {
    return false;
  }
};

class VertexShader : public Shader {
 public:
  VertexShader(uint64_t hash)
      : Shader(xenos::ShaderType::kVertex, hash, nullptr, 0) {
    is_ucode_analyzed_ = true;
  }
};

constexpr uint32_t kBase = 0x40;
constexpr uint32_t kNop = 0x80000000;

uint32_t Type0(uint32_t index, uint32_t count) {
  return ((count - 1) << 16) | index;
}
uint32_t Type3(uint32_t opcode, uint32_t count, bool predicated = false) {
  return 0xC0000000 | ((count - 1) << 16) | (opcode << 8) | predicated;
}

// A command buffer of the guest.
struct Commands {
  std::vector<uint32_t> dwords;

  Commands& Add(std::initializer_list<uint32_t> more) {
    dwords.insert(dwords.end(), more);
    return *this;
  }
  Commands& Draw(bool predicated = false) {
    return Add({Type3(PM4_DRAW_INDX_2, 1, predicated), 0x00030088});
  }
  Commands& CopyMode() {
    return Add({Type0(XE_GPU_REG_RB_MODECONTROL, 1),
                uint32_t(xenos::EdramMode::kCopy)});
  }
  Commands& Source(uint32_t edram_base) {
    return Add({Type0(XE_GPU_REG_RB_COLOR_INFO, 1), edram_base});
  }
  // RB_COPY_CONTROL and the destination, 32 bits per pixel.
  Commands& Copy(uint32_t address, uint32_t pitch, uint32_t height,
                 xenos::CopyCommand command = xenos::CopyCommand::kConvert,
                 bool array = false) {
    return Add({Type0(XE_GPU_REG_RB_COPY_CONTROL, 4), uint32_t(command) << 20,
                address, pitch | (height << 16),
                (uint32_t(xenos::ColorFormat::k_8_8_8_8) << 7) |
                    (uint32_t(array) << 3)});
  }
  Commands& Resolve(uint32_t address, uint32_t pitch = 256,
                    uint32_t height = 256) {
    return Source(kBase).Copy(address, pitch, height).CopyMode().Draw();
  }

  // In a ring of `capacity` dwords with the first command at `start`.
  RingBuffer Ring(std::vector<uint32_t>& ring, size_t start,
                  size_t capacity) const {
    ring.assign(capacity, 0);
    for (size_t i = 0; i < dwords.size(); ++i) {
      ring[(start + i) % capacity] = xe::byte_swap(dwords[i]);
    }
    RingBuffer reader(reinterpret_cast<uint8_t*>(ring.data()),
                      capacity * sizeof(uint32_t));
    reader.set_read_offset(start * sizeof(uint32_t));
    reader.set_write_offset((start + dwords.size()) * sizeof(uint32_t));
    return reader;
  }
  uint32_t Find(uint64_t bin_mask = 1, uint64_t bin_select = 1) const {
    std::vector<uint32_t> ring;
    RegisterFile regs;
    return FindPassResolve(Ring(ring, 0, dwords.size() + 1), regs, bin_mask,
                           bin_select, kBase)
        .address;
  }
};

TEST_CASE("The resolve of a pass in the commands to come", "[gpu]") {
  constexpr uint32_t kAddress = 0x12195000;
  CHECK(Commands().Resolve(kAddress).Find() == kAddress);
  // With more draws before it, and another target's resolve.
  CHECK(Commands()
            .Draw()
            .Add({kNop})
            .Source(kBase + 1)
            .Copy(0x1000000, 256, 256)
            .CopyMode()
            .Draw()
            .Resolve(kAddress)
            .Find() == kAddress);
  CHECK(Commands().Draw().Find() == 0);

  SECTION("every way to write registers") {
    Commands copy = Commands().Resolve(0x1000000);
    copy.dwords.resize(copy.dwords.size() - 2);
    constexpr uint32_t kDestination = XE_GPU_REG_RB_COPY_DEST_BASE;
    auto find = [&](std::initializer_list<uint32_t> packet) {
      return Commands(copy).Add(packet).Draw().Find();
    };
    CHECK(find({Type0(kDestination - 1, 2), 1 << 20, kAddress}) == kAddress);
    CHECK(find({Type0(kDestination, 2) | 0x8000, 0x2000000, kAddress}) ==
          kAddress);
    CHECK(find({Type3(PM4_SET_CONSTANT, 2), 0x40000 | (kDestination & 0x7FF),
                kAddress}) == kAddress);
    CHECK(find({Type3(PM4_SET_CONSTANT, 2), kDestination & 0x7FF, kAddress}) ==
          0x1000000);
    CHECK(find({Type3(PM4_SET_CONSTANT2, 2), kDestination, kAddress}) ==
          kAddress);
    CHECK(find({Type3(PM4_SET_SHADER_CONSTANTS, 2), kDestination, kAddress}) ==
          kAddress);
    // Type 1 only reaches the registers below 0x800, none of a resolve.
    CHECK(find({0x40000000 | (kDestination & 0x7FF), kAddress, kAddress}) ==
          0x1000000);
    // From memory, not followed.
    CHECK(find({Type3(PM4_LOAD_ALU_CONSTANT, 3), 0, 0x40000, 1}) == 0);
    CHECK(find({Type3(PM4_LOAD_ALU_CONSTANT, 3), 0, 0, 1}) == 0x1000000);
  }
  SECTION("commands that may not come") {
    for (uint32_t opcode :
         {PM4_INDIRECT_BUFFER, PM4_INDIRECT_BUFFER_PFD, PM4_WAIT_REG_MEM,
          PM4_COND_WRITE, PM4_COND_EXEC, PM4_REG_RMW, PM4_XE_SWAP}) {
      CHECK(Commands().Add({Type3(opcode, 1), 0}).Resolve(kAddress).Find() ==
            0);
    }
    for (uint32_t packet : {0x00000000u, 0x0BADF00Du, 0xCDCDCDCDu}) {
      CHECK(Commands().Add({packet}).Resolve(kAddress).Find() == 0);
    }
  }
  SECTION("predicated packets") {
    Commands other = Commands().Source(kBase).Copy(kAddress, 256, 256);
    other.CopyMode().Draw(true);
    CHECK(other.Find(1, 1) == kAddress);
    CHECK(other.Find(1, 2) == 0);
    CHECK(Commands(other).Resolve(0x1000000).Find(1, 2) == 0x1000000);
    // The mask and the select change on the way.
    for (uint32_t opcode : {PM4_SET_BIN_MASK_LO, PM4_SET_BIN_SELECT_LO}) {
      Commands bins = Commands().Add({Type3(opcode, 1), 3});
      bins.dwords.insert(bins.dwords.end(), other.dwords.begin(),
                         other.dwords.end());
      CHECK(bins.Find(1, 2) == kAddress);
      CHECK(bins.Find(2, 1) == kAddress);
    }
    Commands high = Commands().Add({Type3(PM4_SET_BIN_MASK, 2), 1, 0});
    high.Add({Type3(PM4_SET_BIN_SELECT_HI, 1), 1});
    high.dwords.insert(high.dwords.end(), other.dwords.begin(),
                       other.dwords.end());
    CHECK(high.Find(1, 2) == kAddress);
  }
  SECTION("copies whose memory isn't known") {
    auto find = [&](uint32_t pitch, uint32_t height, xenos::CopyCommand command,
                    bool array) {
      return Commands()
          .Source(kBase)
          .Copy(kAddress, pitch, height, command, array)
          .CopyMode()
          .Draw()
          .Resolve(0x1000000)
          .Find();
    };
    CHECK(find(256, 256, xenos::CopyCommand::kRaw, false) == kAddress);
    CHECK(find(256, 256, xenos::CopyCommand::kRaw, true) == 0);
    CHECK(find(256, 256, xenos::CopyCommand::kNull, false) == 0);
    CHECK(find(256, 256, xenos::CopyCommand::kConvertTo1111, false) == 0);
    CHECK(find(0, 256, xenos::CopyCommand::kRaw, false) == 0);
    CHECK(find(256, 0, xenos::CopyCommand::kRaw, false) == 0);
  }
  SECTION("too far") {
    auto find = [&](uint32_t nops) {
      Commands commands;
      commands.dwords.assign(nops, kNop);
      return commands.Resolve(kAddress).Find();
    };
    const uint32_t resolve = uint32_t(Commands().Resolve(0).dwords.size());
    CHECK(find(4096 - resolve) == kAddress);
    CHECK(find(4097 - resolve) == 0);
  }
}

TEST_CASE("A pass's resolve is only looked for in what was submitted",
          "[gpu]") {
  constexpr uint32_t kAddress = 0x12195000;
  const Commands commands = Commands().Draw().Resolve(kAddress);
  const size_t size = commands.dwords.size();
  RegisterFile regs;
  std::vector<uint32_t> ring;
  auto find = [&](RingBuffer reader) {
    return FindPassResolve(reader, regs, 1, 1, kBase).address;
  };

  // Around the end of the ring, at every place.
  for (size_t start = 0; start < size + 5; ++start) {
    CHECK(find(commands.Ring(ring, start, size + 5)) == kAddress);
  }
  // The rest is in the ring already, but not submitted.
  for (size_t submitted = 1; submitted < size; ++submitted) {
    RingBuffer reader = commands.Ring(ring, 0, size + 5);
    reader.set_write_offset(submitted * sizeof(uint32_t));
    CHECK(find(reader) == 0);
  }
  // Memory that can't be read right behind an indirect buffer cut off anywhere.
  const size_t page = xe::memory::page_size();
  auto pages = static_cast<uint8_t*>(xe::memory::AllocFixed(
      nullptr, page * 2, xe::memory::AllocationType::kReserveCommit,
      xe::memory::PageAccess::kReadWrite));
  REQUIRE(pages);
  REQUIRE(xe::memory::Protect(pages + page, page,
                              xe::memory::PageAccess::kNoAccess));
  commands.Ring(ring, 0, size + 1);
  // The draw itself has been read.
  for (size_t length = 3; length <= size; ++length) {
    const size_t bytes = length * sizeof(uint32_t);
    std::memcpy(pages + page - bytes, ring.data(), bytes);
    RingBuffer reader(pages + page - bytes, bytes);
    reader.set_write_offset(bytes);
    reader.AdvanceRead(2 * sizeof(uint32_t));
    CHECK(find(reader) == (length == size ? kAddress : 0));
  }
  xe::memory::DeallocFixed(pages, page * 2,
                           xe::memory::DeallocationType::kRelease);
}

struct StandInDraws {
  RegisterFile regs;
  Memory memory;
  StandInRenderTargetCache cache{regs, memory};
  VertexShader vertex_shader{1};
  uint32_t base = kBase;
  bool merges_strips = false;

  // Whether a color draw waits for its pipeline that is resolved to the memory
  // afterwards.
  bool Waits(uint64_t frame, uint32_t address, uint32_t depth_control = 0,
             uint32_t height = 256, uint32_t target_size = 512,
             uint32_t color_mask = 0b1111) {
    reg::RB_SURFACE_INFO surface_info = {};
    surface_info.surface_pitch = target_size;
    regs[XE_GPU_REG_RB_SURFACE_INFO] = surface_info.value;
    regs[XE_GPU_REG_RB_MODECONTROL] = uint32_t(xenos::EdramMode::kColorDepth);
    regs[XE_GPU_REG_RB_COLOR_INFO] = base;
    reg::PA_SC_WINDOW_SCISSOR_BR scissor_br = {};
    scissor_br.br_x = target_size;
    scissor_br.br_y = target_size;
    regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR] = scissor_br.value;
    regs[XE_GPU_REG_PA_SC_SCREEN_SCISSOR_BR] = scissor_br.value;
    reg::RB_DEPTHCONTROL depth;
    depth.value = depth_control;
    // The window offset is in the render target's base, not in the guest's.
    REQUIRE(cache.Update(true, depth, color_mask, vertex_shader, 8));
    cache.GetPipelineStandInWaitReason(frame, vertex_shader, nullptr, false,
                                       false, false);
    std::vector<uint32_t> ring;
    const Commands commands = Commands().Resolve(address, 256, height);
    const RingBuffer reader =
        commands.Ring(ring, 0, commands.dwords.size() + 1);
    return cache.GetOneOffPassWaitReason(frame, depth, color_mask,
                                         merges_strips ? nullptr : &reader, 1,
                                         1) != nullptr;
  }
  void Resolved(uint64_t frame, uint32_t address, uint32_t length = 0x40000) {
    cache.NoteResolveWritten(frame, address, length);
  }
};

TEST_CASE("One-off passes into a render target drawn in every frame wait",
          "[gpu]") {
  constexpr uint32_t kBloom = 0x1000000;
  StandInDraws draws;
  for (uint64_t frame = 1; frame < 100; ++frame) {
    bool waits = draws.Waits(frame, kBloom);
    // Not drawn recently in the first frame, which is another rule's.
    CHECK_FALSE(waits);
    draws.Resolved(frame, kBloom);
  }

  SECTION("neighbors in memory in one frame") {
    // Skyrim resolves the faces of two characters next to each other.
    CHECK(draws.Waits(100, 0x12195000));
    CHECK(draws.Waits(100, 0x12195000));
    draws.Resolved(100, 0x12195000);
    CHECK(draws.Waits(100, 0x121D5000));
    draws.Resolved(100, 0x121D5000);
    CHECK_FALSE(draws.Waits(100, 0x12195000));
    CHECK_FALSE(draws.Waits(100, 0x121D5000));
    CHECK_FALSE(draws.Waits(100, kBloom));
  }
  SECTION("a part of the memory") {
    CHECK_FALSE(draws.Waits(100, kBloom + 0x3F000));
    CHECK(draws.Waits(100, kBloom + 0x40000));
    CHECK_FALSE(draws.Waits(100, kBloom - 0x3F000));
    CHECK(draws.Waits(100, kBloom - 0x40000));
    // The last rows of tiles are written whole.
    CHECK_FALSE(draws.Waits(100, kBloom - 0x47000, 0, 257));
  }
  SECTION("memory last written a few frames ago") {
    CHECK_FALSE(draws.Waits(103, kBloom));
    draws.Resolved(103, 0x5000000);
    CHECK(draws.Waits(104, kBloom));
  }
  SECTION("draws with depth or stencil") {
    for (uint32_t depth_control : {0b001, 0b010, 0b100}) {
      CHECK_FALSE(draws.Waits(100, 0x12195000, depth_control));
    }
  }
  SECTION("draws without color") {
    CHECK_FALSE(draws.Waits(100, 0x12195000, 0, 256, 512, 0));
  }
  SECTION("merged strips, drawn in every frame") {
    draws.merges_strips = true;
    CHECK_FALSE(draws.Waits(100, 0x12195000));
  }
  SECTION("a render target not drawn recently") {
    // In tiles of its own.
    draws.base = kBase + 512;
    CHECK_FALSE(draws.Waits(100, 0x12195000, 0, 256, 1280));
  }
}

TEST_CASE("Passes into tiles of another render target wait", "[gpu]") {
  constexpr uint32_t kPicture = 0x1000000;
  StandInDraws draws;
  auto scene = [&](uint64_t frame) {
    return draws.Waits(frame, kPicture, 0b110, 256, 1280);
  };
  for (uint64_t frame = 1; frame < 100; ++frame) {
    draws.cache.AdvanceRenderTargetUseFrame();
    // The scene, then the pass making the picture in the same tiles.
    CHECK_FALSE(scene(frame));
    CHECK(draws.Waits(frame, kPicture));
    // The first draw may have covered only a part of them.
    CHECK(draws.Waits(frame, kPicture));
    draws.Resolved(frame, kPicture);
    // The rest, such as the sky, may come after another pass elsewhere.
    draws.base = kBase + 1024;
    draws.Waits(frame, kPicture);
    draws.base = kBase;
    for (uint32_t depth_control : {0b000, 0b001, 0b010}) {
      CHECK(draws.Waits(frame, kPicture, depth_control));
    }
    // An object of the scene.
    CHECK_FALSE(draws.Waits(frame, kPicture, 0b110));
  }
  // Over the picture of the last frame.
  draws.cache.AdvanceRenderTargetUseFrame();
  CHECK_FALSE(draws.Waits(100, kPicture));
  // Blending keeps what is in the tiles.
  CHECK_FALSE(scene(100));
  reg::RB_BLENDCONTROL blend = {};
  blend.color_destblend = xenos::BlendFactor::kOneMinusSrcAlpha;
  draws.regs[XE_GPU_REG_RB_BLENDCONTROL0] = blend.value;
  CHECK_FALSE(draws.Waits(100, kPicture));
  draws.regs[XE_GPU_REG_RB_BLENDCONTROL0] = 0;
  CHECK(draws.Waits(100, kPicture));
  // Begun by a draw of the scene. Lighting it in place waits.
  for (uint32_t depth_control : {0b001, 0b010}) {
    CHECK_FALSE(scene(100));
    CHECK_FALSE(draws.Waits(100, kPicture, depth_control));
    CHECK_FALSE(draws.Waits(100, kPicture, 0b010));
    CHECK(draws.Waits(100, kPicture));
  }
  // Begun by a clear, a rectangle over the contents. What is drawn into it
  // without depth waits, such as a color curve.
  CHECK_FALSE(scene(100));
  reg::VGT_DRAW_INITIATOR draw_initiator = {};
  draw_initiator.prim_type = xenos::PrimitiveType::kRectangleList;
  draw_initiator.num_indices = 3;
  draws.regs[XE_GPU_REG_VGT_DRAW_INITIATOR] = draw_initiator.value;
  reg::PA_CL_CLIP_CNTL clip_cntl = {};
  clip_cntl.clip_disable = 1;
  draws.regs[XE_GPU_REG_PA_CL_CLIP_CNTL] = clip_cntl.value;
  CHECK(draws.Waits(100, kPicture));
  draws.regs[XE_GPU_REG_VGT_DRAW_INITIATOR] = 0;
  CHECK_FALSE(draws.Waits(100, kPicture, 0b010));
  CHECK(draws.Waits(100, kPicture));
  // In the merged strips of a tiled frame too.
  draws.merges_strips = true;
  CHECK(draws.Waits(100, kPicture));
}

TEST_CASE("The late reason to wait is asked for only if it matters", "[gpu]") {
  RegisterFile regs;
  Memory memory;
  StandInRenderTargetCache cache(regs, memory);
  VertexShader vertex_shader(1);
  uint32_t asked = 0;
  uint32_t expedited = 0;
  auto await = [&](const char* reason, const char* late_reason,
                   bool skip_allowed, bool placeholder, bool pending) {
    asked = 0;
    expedited = 0;
    return AwaitDrawPipeline(
        cache, reason, skip_allowed, vertex_shader, nullptr,
        [&]() {
          ++asked;
          return late_reason;
        },
        [&]() { return placeholder || !pending || expedited; },
        [&]() { return pending; }, [&]() { ++expedited; });
  };

  SECTION("a pending pipeline") {
    CHECK(await(nullptr, "late", true, true, true));
    CHECK(asked == 1);
    CHECK(expedited == 1);
    CHECK(await(nullptr, nullptr, true, true, true));
    CHECK(asked == 1);
    CHECK(expedited == 0);
    // Nothing to draw with.
    CHECK_FALSE(await(nullptr, nullptr, true, false, true));
    CHECK(expedited == 0);
  }
  SECTION("a ready pipeline") {
    CHECK(await(nullptr, "late", true, true, false));
    CHECK(asked == 0);
    CHECK(expedited == 0);
  }
  SECTION("another reason") {
    CHECK(await("early", "late", true, true, true));
    CHECK(asked == 0);
    CHECK(expedited == 1);
    // An occlusion query can't skip the draw.
    CHECK(await(nullptr, "late", false, false, true));
    CHECK(asked == 0);
    CHECK(expedited == 1);
  }
}

}  // namespace test
}  // namespace gpu
}  // namespace xe
