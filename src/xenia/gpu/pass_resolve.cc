/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/pass_resolve.h"

#include <algorithm>
#include <iterator>

#include "xenia/base/math.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/texture_info.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {

using namespace xe::gpu::xenos;

namespace {

// The registers a resolve depends on, as the commands read so far leave them.
class ResolveRegisters {
 public:
  explicit ResolveRegisters(const RegisterFile& regs) {
    for (size_t i = 0; i < std::size(kIndices); ++i) {
      values_[i] = regs[kIndices[i]];
    }
  }

  uint32_t GetValue(uint32_t index) const {
    return values_[std::find(std::begin(kIndices), std::end(kIndices), index) -
                   std::begin(kIndices)];
  }
  template <typename T>
  T Get(uint32_t index = T::register_index) const {
    T value;
    value.value = GetValue(index);
    return value;
  }

  // Writes the reader's next dwords to as many registers.
  void WriteRange(const RingBuffer& reader, uint32_t first, uint32_t count) {
    for (size_t i = 0; i < std::size(kIndices); ++i) {
      uint32_t offset = kIndices[i] - first;
      if (offset < count) {
        RingBuffer value_reader = reader;
        value_reader.AdvanceRead(offset * sizeof(uint32_t));
        values_[i] = value_reader.ReadAndSwap<uint32_t>();
      }
    }
  }

 private:
  static constexpr uint32_t kIndices[] = {
      XE_GPU_REG_RB_COLOR_INFO,      XE_GPU_REG_RB_COLOR1_INFO,
      XE_GPU_REG_RB_COLOR2_INFO,     XE_GPU_REG_RB_COLOR3_INFO,
      XE_GPU_REG_RB_DEPTH_INFO,      XE_GPU_REG_RB_MODECONTROL,
      XE_GPU_REG_RB_COPY_CONTROL,    XE_GPU_REG_RB_COPY_DEST_BASE,
      XE_GPU_REG_RB_COPY_DEST_PITCH, XE_GPU_REG_RB_COPY_DEST_INFO,
  };
  uint32_t values_[std::size(kIndices)];
};

uint32_t GetSourceBase(const ResolveRegisters& regs) {
  uint32_t source = regs.Get<reg::RB_COPY_CONTROL>().copy_src_select;
  return source < xenos::kMaxColorRenderTargets
             ? regs.Get<reg::RB_COLOR_INFO>(
                       reg::RB_COLOR_INFO::rt_register_indices[source])
                   .color_base
             : regs.Get<reg::RB_DEPTH_INFO>().depth_base;
}

ResolveDestination GetDestination(const ResolveRegisters& regs) {
  auto copy_command = regs.Get<reg::RB_COPY_CONTROL>().copy_command;
  auto dest_info = regs.Get<reg::RB_COPY_DEST_INFO>();
  if ((copy_command != xenos::CopyCommand::kRaw &&
       copy_command != xenos::CopyCommand::kConvert) ||
      dest_info.copy_dest_array) {
    return {};
  }
  // Tiled in 32x32 blocks, so the rows below the height in the last ones are
  // written too.
  auto dest_pitch = regs.Get<reg::RB_COPY_DEST_PITCH>();
  uint32_t length =
      (dest_pitch.copy_dest_pitch & ~(xenos::kTextureTileWidthHeight - 1)) *
      xe::align(uint32_t(dest_pitch.copy_dest_height),
                xenos::kTextureTileWidthHeight) *
      FormatInfo::Get(uint32_t(dest_info.copy_dest_format))->bytes_per_block();
  if (!length) {
    return {};
  }
  uint32_t base = regs.GetValue(XE_GPU_REG_RB_COPY_DEST_BASE) & 0x1FFFFFFF;
  uint32_t start = base & ~uint32_t(0xFFF);
  return {start, xe::align(base + length, uint32_t(0x1000)) - start};
}

}  // namespace

ResolveDestination FindPassResolve(RingBuffer reader, const RegisterFile& regs,
                                   uint64_t bin_mask, uint64_t bin_select,
                                   uint32_t edram_base) {
  // Most resolves come within 256 dwords, nearly all within these.
  constexpr uint32_t kMaxDwords = 4096;
  ResolveRegisters resolve_regs(regs);
  uint32_t dwords_read = 0;
  while (reader.read_count()) {
    uint32_t packet = reader.ReadAndSwap<uint32_t>();
    if (!packet || packet == 0x0BADF00D || packet == 0xCDCDCDCD) {
      return {};
    }
    uint32_t type = packet >> 30;
    uint32_t count = type == 1   ? 2
                     : type == 2 ? 0
                                 : ((packet >> 16) & 0x3FFF) + 1;
    dwords_read += 1 + count;
    if (count * sizeof(uint32_t) > reader.read_count() ||
        dwords_read > kMaxDwords) {
      return {};
    }
    RingBuffer data = reader;
    reader.AdvanceRead(count * sizeof(uint32_t));
    if (type == 0) {
      if (packet & (1 << 15)) {
        // Every dword to one register, the last one stays.
        data.AdvanceRead((count - 1) * sizeof(uint32_t));
        count = 1;
      }
      resolve_regs.WriteRange(data, packet & 0x7FFF, count);
      continue;
    }
    if (type == 1) {
      resolve_regs.WriteRange(data, packet & 0x7FF, 1);
      data.AdvanceRead(sizeof(uint32_t));
      resolve_regs.WriteRange(data, (packet >> 11) & 0x7FF, 1);
      continue;
    }
    if (type == 2 || ((packet & 1) && !(bin_mask & bin_select))) {
      continue;
    }
    uint32_t first = data.ReadAndSwap<uint32_t>();
    switch ((packet >> 8) & 0x7F) {
      case PM4_SET_BIN_MASK_LO:
        bin_mask = (bin_mask & ~uint64_t(UINT32_MAX)) | first;
        break;
      case PM4_SET_BIN_MASK_HI:
        bin_mask = (bin_mask & UINT32_MAX) | (uint64_t(first) << 32);
        break;
      case PM4_SET_BIN_SELECT_LO:
        bin_select = (bin_select & ~uint64_t(UINT32_MAX)) | first;
        break;
      case PM4_SET_BIN_SELECT_HI:
        bin_select = (bin_select & UINT32_MAX) | (uint64_t(first) << 32);
        break;
      case PM4_SET_BIN_MASK:
      case PM4_SET_BIN_SELECT: {
        if (count < 2) {
          return {};
        }
        uint64_t& bins =
            ((packet >> 8) & 0x7F) == PM4_SET_BIN_MASK ? bin_mask : bin_select;
        bins = (uint64_t(first) << 32) | data.ReadAndSwap<uint32_t>();
      } break;
      case PM4_SET_CONSTANT:
        if (((first >> 16) & 0xFF) == 4) {
          resolve_regs.WriteRange(data, 0x2000 + (first & 0x7FF), count - 1);
        }
        break;
      case PM4_SET_CONSTANT2:
      case PM4_SET_SHADER_CONSTANTS:
        resolve_regs.WriteRange(data, first & 0xFFFF, count - 1);
        break;
      case PM4_LOAD_ALU_CONSTANT:
        // Registers from memory.
        if (count < 2 || ((data.ReadAndSwap<uint32_t>() >> 16) & 0xFF) == 4) {
          return {};
        }
        break;
      case PM4_DRAW_INDX:
      case PM4_DRAW_INDX_2:
        if (resolve_regs.Get<reg::RB_MODECONTROL>().edram_mode ==
                xenos::EdramMode::kCopy &&
            GetSourceBase(resolve_regs) == edram_base) {
          return GetDestination(resolve_regs);
        }
        break;
      case PM4_INDIRECT_BUFFER:
      case PM4_INDIRECT_BUFFER_PFD:
      case PM4_WAIT_REG_MEM:
      case PM4_COND_WRITE:
      case PM4_COND_EXEC:
      case PM4_REG_RMW:
      case PM4_XE_SWAP:
        return {};
      default:
        break;
    }
  }
  return {};
}

}  // namespace gpu
}  // namespace xe
