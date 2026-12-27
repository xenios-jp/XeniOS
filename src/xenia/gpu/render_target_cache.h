/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_RENDER_TARGET_CACHE_H_
#define XENIA_GPU_RENDER_TARGET_CACHE_H_

#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/assert.h"
#include "xenia/base/cvar.h"
#include "xenia/base/ring_buffer.h"
#include "xenia/gpu/draw_extent_estimator.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/pass_resolve.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/shader.h"
#include "xenia/gpu/strip_merge.h"
#include "xenia/gpu/xenos.h"

DECLARE_bool(debug_msaa_2x_as_4x);
DECLARE_string(edram_tile_count);
DECLARE_bool(depth_transfer_not_equal_test);
DECLARE_bool(direct_host_resolve);
DECLARE_bool(depth_float24_round);
DECLARE_bool(depth_float24_convert_in_pixel_shader);
DECLARE_bool(draw_resolution_scaled_texture_offsets);
DECLARE_bool(gamma_render_target_as_unorm16);
DECLARE_bool(native_stencil_value_output);
DECLARE_bool(snorm16_render_target_full_range);

namespace xe {
namespace gpu {

class RenderTargetCache {
 public:
  // High-level emulation logic implementation path.
  enum class Path {
    // Approximate method using conventional host render targets and copying
    // ("transferring ownership" of tiles) between render targets to support
    // aliasing.
    //
    // May be irreparably inaccurate, completely at the mercy of the host API's
    // fixed-function output-merger, primarily because it has to perform
    // blending - and when using a different pixel format, it will behave
    // differently (the most important factor here is the range - it's clamped
    // for normalized formats, but not for floating-point ones).
    //
    // On a Direct3D 11-level device, formats which can be mapped directly
    // (disregarding things like blending internal precision details):
    // - 8_8_8_8
    // - 2_10_10_10
    // - 32_FLOAT
    // - 32_32_FLOAT
    // - D24S8
    // Can be mapped directly, but require handling in shaders:
    // - D24FS8 with truncated SV_DepthLessEqual output (or SV_Depth, which is
    //   suboptimal, as it prevents early depth / stencil from working). To
    //   support bit-exact reinterpretation to and from D24F for unmodified
    //   areas using pixel shader depth output without unrestricted depth range,
    //   0...1 of the guest depth should be mapped to 0...0.5 on the host in the
    //   viewport and conversion.
    // Can be mapped directly, but not supporting rare edge cases:
    // - 16_16_FLOAT, k_16_16_16_16_FLOAT - the Xenos float16 doesn't have
    //   special values.
    // Significant differences:
    // - 8_8_8_8_GAMMA - the piecewise linear gamma precision distribution
    //   encoding is very different from sRGB. Linear space blending can be
    //   obtained by promoting to R16G16B16A16_UNORM, but for compact storage,
    //   conversion in pixel shader output may be done, though it results in
    //   incorrect blending, especially visible on decals in 4D5307E6. Emulating
    //   by replacing the encoding with sRGB for render target writes and
    //   resolved texture reads could work for some games, but certain games,
    //   such as 4541080F, perform piecewise gamma encoding calculations in
    //   their code, and that produces noticeably incorrect results if the
    //   encoding is changed in guest texture memory.
    // - 2_10_10_10_FLOAT - ranges significantly different than in float16, much
    //   smaller RGB range, and alpha is fixed-point and has only 2 bits.
    // - 16_16, 16_16_16_16 - has -32 to 32 range, not -1 to 1 - need either to
    //   truncate the range for blending to work correctly, or divide by 32 in
    //   shaders breaking multiplication in blending.
    kHostRenderTargets,

    // Custom output-merger implementation, with full per-pixel and per-sample
    // control, however, only available on hosts with raster-ordered writes from
    // pixel shaders.
    kPixelShaderInterlock,
  };

  // Pixel shader interlock implementation helpers.

  // Appended to the format in the format constant via bitwise OR.
  enum : uint32_t {
    kPSIColorFormatFlag_64bpp_Shift = xenos::kColorRenderTargetFormatBits,
    // Requires clamping of blending sources and factors.
    kPSIColorFormatFlag_FixedPointColor_Shift,
    kPSIColorFormatFlag_FixedPointAlpha_Shift,

    kPSIColorFormatFlag_64bpp = uint32_t(1) << kPSIColorFormatFlag_64bpp_Shift,
    kPSIColorFormatFlag_FixedPointColor =
        uint32_t(1) << kPSIColorFormatFlag_FixedPointColor_Shift,
    kPSIColorFormatFlag_FixedPointAlpha =
        uint32_t(1) << kPSIColorFormatFlag_FixedPointAlpha_Shift,
  };

  static constexpr uint32_t AddPSIColorFormatFlags(
      xenos::ColorRenderTargetFormat format) {
    uint32_t format_flags = uint32_t(format);
    if (format == xenos::ColorRenderTargetFormat::k_16_16_16_16 ||
        format == xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT ||
        format == xenos::ColorRenderTargetFormat::k_32_32_FLOAT) {
      format_flags |= kPSIColorFormatFlag_64bpp;
    }
    if (format == xenos::ColorRenderTargetFormat::k_8_8_8_8 ||
        format == xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA ||
        format == xenos::ColorRenderTargetFormat::k_2_10_10_10 ||
        format == xenos::ColorRenderTargetFormat::k_16_16 ||
        format == xenos::ColorRenderTargetFormat::k_16_16_16_16 ||
        format == xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10) {
      format_flags |= kPSIColorFormatFlag_FixedPointColor |
                      kPSIColorFormatFlag_FixedPointAlpha;
    } else if (format == xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT ||
               format == xenos::ColorRenderTargetFormat::
                             k_2_10_10_10_FLOAT_AS_16_16_16_16) {
      format_flags |= kPSIColorFormatFlag_FixedPointAlpha;
    }
    return format_flags;
  }

  static void GetPSIColorFormatInfo(xenos::ColorRenderTargetFormat format,
                                    uint32_t write_mask, float& clamp_rgb_low,
                                    float& clamp_alpha_low,
                                    float& clamp_rgb_high,
                                    float& clamp_alpha_high,
                                    uint32_t& keep_mask_low,
                                    uint32_t& keep_mask_high);
  // Whether an aliased color write touches enabled depth or stencil bits.
  static bool ColorOverlapsDepthStencil(
      xenos::ColorRenderTargetFormat color_format, uint32_t color_keep_mask_low,
      uint32_t color_keep_mask_high,
      reg::RB_DEPTHCONTROL normalized_depth_control);

  virtual ~RenderTargetCache();

  // See DrawExtentEstimator::SetUnfinishedGpuWritesQuery.
  void SetUnfinishedGpuWritesQuery(
      std::function<bool(uint32_t address, uint32_t length)> query) {
    draw_extent_estimator_.SetUnfinishedGpuWritesQuery(std::move(query));
  }

  virtual Path GetPath() const = 0;

  // Resolution scaling on the EDRAM side is performed by multiplying the EDRAM
  // tile size by the resolution scale.
  // Note: Only integer scaling factors are provided because fractional ones,
  // even with 0.5 granularity, cause significant issues in addition to the ones
  // already present with integer scaling. 1.5 (from 1280x720 to 1920x1080) may
  // be useful, but it would cause pixel coverage issues with odd dimensions of
  // screen-space geometry, most importantly 1x1 that is often the final step in
  // reduction algorithms such as average luminance computation in HDR. A
  // single-pixel quad, either 0...1 without half-pixel offset or 0.5...1.5 with
  // it (covers only the first pixel according the top-left rule), with 1.5x
  // resolution scaling, would become 0...1.5 (only the first pixel covered) or
  // 0.75...2.25 (only the second). The workaround used in Xenia for 2x and 3x
  // resolution scaling for filling the gap caused by the half-pixel offset
  // becoming whole-pixel - stretching the second column / row of pixels into
  // the first - will not work in this case, as for one-pixel primitives without
  // half-pixel offset (covering only the first pixel, but not the second, with
  // 1.5x), it will actually cause the pixel to be erased with 1.5x scaling. As
  // within one pass there can be geometry both with and without the half-pixel
  // offset (not only depending on PA_SU_VTX_CNTL::PIX_CENTER, but also with the
  // half-pixel offset possibly reverted manually), the emulator can't decide
  // whether the stretching workaround actually needs to be used. So, with 1.5x,
  // depending on how the game draws its screen-space effects and on whether the
  // workaround is used, in some cases, nothing will just be drawn to the first
  // pixel, while in other cases, the effect will be drawn to it, but the
  // stretching workaround will replace it with the undefined value in the
  // second pixel. Also, with 1.5x, rounding of integer coordinates becomes
  // complicated, also in part due to the half-pixel offset. Odd texture sizes
  // would need to be rounded down, as according to the top-left rule, a 1.5x1.5
  // quad at the 0 or 0.75 origin (after the scaling) will cover only 1 pixel -
  // so, if the resulting texture was 2x2 rather than 1x1, undefined pixels
  // would participate in filtering. However, 1x1 scissor rounded to 1x1, with
  // the half-pixel offset of vertices, would cause the entire 0.75...2.25 quad
  // to be discarded.
  uint32_t draw_resolution_scale_x() const { return draw_resolution_scale_x_; }
  uint32_t draw_resolution_scale_y() const { return draw_resolution_scale_y_; }

  // 2048 on real hardware.
  // kEdramTileCountMax with the extended edram_tile_count.
  uint32_t edram_tile_count() const { return edram_tile_count_; }
  uint32_t edram_size_bytes() const {
    return edram_tile_count_ * xenos::kEdramTileSizeBytes;
  }
  // Register bases wrap at the tile count.
  // Real hardware only reads 11 bits.
  uint32_t WrapEdramBase(uint32_t base_tiles) const {
    return base_tiles & (edram_tile_count_ - 1);
  }

  bool IsDrawResolutionScaled() const {
    return draw_resolution_scale_x() > 1 || draw_resolution_scale_y() > 1;
  }

  // Whether surfaces with this pitch render native per the scale threshold.
  // Compares the tile-aligned width, so it's a pure function of key fields.
  bool IsScaleNativeForPitch(uint32_t pitch_tiles_at_32bpp,
                             xenos::MsaaSamples msaa_samples) const;
  // Same for RB_SURFACE_INFO
  bool IsDrawScaleNative() const;
  // Scale of the current draw, the global scale or 1x1 under the threshold.
  // Everything per-draw must use these so a draw never mixes scales.
  // Quietly assuming the global scale all but promises a bunch of mixed-
  // space artifacts (trust me).
  uint32_t GetDrawScaleX() const {
    return IsDrawScaleNative() ? 1 : draw_resolution_scale_x();
  }
  uint32_t GetDrawScaleY() const {
    return IsDrawScaleNative() ? 1 : draw_resolution_scale_y();
  }

  // Virtual (both the common code and the implementation may do something
  // here), don't call from destructors (does work not needed for shutdown
  // also).
  virtual void ClearCache();

  virtual void BeginFrame();
  // Call once per frame. Render targets used in the last few frames aren't
  // reused.
  void AdvanceRenderTargetUseFrame() { ++render_target_use_frame_; }

  // Keeps each tile on one window offset path. If a draw has to leave its
  // offset in the viewport, later draws with the same offset, surface pitch,
  // and MSAA do the same until a frame passes without one. This keeps a tiled
  // depth prepass, and the passes using it, on the same transform instead of
  // moving the tile between host render targets.
  int32_t GetWindowOffsetTiles(const RegisterFile& regs,
                               reg::RB_DEPTHCONTROL normalized_depth_control,
                               uint32_t normalized_color_mask, uint64_t frame);

  virtual bool Update(bool is_rasterization_done,
                      reg::RB_DEPTHCONTROL normalized_depth_control,
                      uint32_t normalized_color_mask,
                      const Shader& vertex_shader, int32_t window_offset_tiles);

  // Whether a draw with this depth control may change depth or stencil.
  static bool DoesDepthControlWrite(
      reg::RB_DEPTHCONTROL normalized_depth_control,
      reg::RB_STENCILREFMASK stencil_ref_mask,
      reg::RB_STENCILREFMASK stencil_ref_mask_bf) {
    const reg::RB_DEPTHCONTROL dc = normalized_depth_control;
    if (dc.z_enable && dc.z_write_enable) {
      return true;
    }
    if (!dc.stencil_enable) {
      return false;
    }
    if (stencil_ref_mask.stencilwritemask &&
        (dc.stencilfail != xenos::StencilOp::kKeep ||
         dc.stencilzpass != xenos::StencilOp::kKeep ||
         dc.stencilzfail != xenos::StencilOp::kKeep)) {
      return true;
    }
    return dc.backface_enable && stencil_ref_mask_bf.stencilwritemask &&
           (dc.stencilfail_bf != xenos::StencilOp::kKeep ||
            dc.stencilzpass_bf != xenos::StencilOp::kKeep ||
            dc.stencilzfail_bf != xenos::StencilOp::kKeep);
  }

  // Depth clear retarget (depth_clear_retarget_4x). For the next Update only:
  // whether the draw is a rasterized rectangle list with no pixel shader,
  // memexport or tessellation, which only the command processor knows.
  void SetDepthClearRetargetCandidate(bool candidate) {
    depth_clear_retarget_candidate_ = candidate;
  }
  // The rows the last update's draw can reach, UINT32_MAX if not known: no more
  // than its scissor has, but far fewer for a clear that leaves that open.
  uint32_t last_update_height_used() const { return last_update_height_used_; }
  // Changes whenever the owner of any EDRAM tile may have changed.
  uint64_t ownership_changes() const { return ownership_changes_; }

  // Whether the last Update wrote the draw's depth into the 1x render target
  // owning the tiles instead of binding the 4x view the guest set up: the
  // update changed nothing else and the draw must not be drawn.
  bool last_update_depth_clear_retargeted() const {
    return last_update_depth_clear_owner_ != nullptr;
  }
  // Returns bits where 0 is whether a depth render target is currently bound on
  // the host and 1... are whether the same applies to color render targets, and
  // formats (resource formats, but if needed, with gamma taken into account) of
  // each.
  uint32_t GetLastUpdateBoundRenderTargets(
      uint32_t* depth_and_color_formats_out = nullptr) const;
  // Takes away what isn't of the render targets the last updated draw uses.
  // Update leaves out one with the EDRAM base of another, but its slot may have
  // a render target that only other draws of the pass use.
  void KeepUsedRenderTargets(reg::RB_DEPTHCONTROL& normalized_depth_control,
                             uint32_t& normalized_color_mask) const;

  // Why a draw has to wait for its real pipeline rather than use an async
  // stand-in (a placeholder, or skipping the draw), or nullptr if a stand-in is
  // fine. A stand-in only suits a pass redrawn every frame. The draw waits for
  // a new vertex shader drawing to a render target not drawn recently (maybe a
  // one-off render to a texture), a small render target (generated data) or
  // pixel shader memexport, whose output isn't redone. A new vertex shader with
  // memexport waits too, as its output may be written only once. Nothing uses a
  // stand-in while the storage warm-up runs or for shaders in
  // async_shader_inline_hashes. Call once per draw, after Update.
  const char* GetPipelineStandInWaitReason(uint64_t frame,
                                           Shader& vertex_shader,
                                           const Shader* pixel_shader,
                                           bool vertex_memexport_used,
                                           bool pixel_memexport_used,
                                           bool storage_warm_up_running);
  // The same for a draw into tiles that its render target took over from
  // another one in this frame. A stand-in would leave the contents of that one,
  // or what the pass drew first (a clear, normals to be lit), in the picture.
  // Draws without depth or stencil wait unless they blend over the contents. In
  // a pass begun without them, such as lighting, the draws split the screen up
  // to the sky: those using depth or stencil but not writing depth wait too. A
  // pass begun with depth is the scene itself, and most of a new one's first
  // frame would wait. Also for a pass without depth or stencil drawn once into
  // a render target that other passes use in every frame. The resolve ending
  // the pass tells it from those: no resolve of the last frames wrote to its
  // destination. Reads on in the command buffer, so call it only for a draw
  // whose pipeline isn't ready. The reader is null for the merged strips of a
  // tiled frame, which are drawn in every frame.
  const char* GetOneOffPassWaitReason(
      uint64_t frame, reg::RB_DEPTHCONTROL normalized_depth_control,
      uint32_t normalized_color_mask, const RingBuffer* reader,
      uint64_t bin_mask, uint64_t bin_select);
  // Call after every resolve that wrote memory.
  void NoteResolveWritten(uint64_t frame, uint32_t address, uint32_t length);
  std::string GetLastUpdateDrawTargetName() const;

  // Writes the EDRAM contents into the trace, so a replay starts from the same
  // state the capture did. Split because the readback goes through the
  // implementation's submission - Submit records it, Complete maps the result
  // afterwards. Submit returns whether there is anything for Complete to read.
  bool InitializeTraceSubmitDownloads();
  void InitializeTraceCompleteDownloads();
  // Writes the trace EDRAM readback to a raw file.
  bool WriteEdramSnapshotToFile(const std::filesystem::path& path);

  // Strip merge (strip_merge.h). The controller decides; the backend calls
  // these.
  void SetStripMerge(StripMerge* strip_merge) {
    strip_merge_ = strip_merge;
    if (strip_merge) {
      strip_merge->set_edram_tile_count(edram_tile_count_);
    }
  }
  // Render targets at the strip surface become strip-merged ones, with a band
  // for each strip. All of them have the same band shape: another one than the
  // last session's needs all of those gone (SetStripMergeBands). Null if
  // merging, else why not.
  const char* BeginStripMerge(const StripMerge::Layout& layout);
  // Merging, after all of the first strip: the later strips' draws are done,
  // but not into tiles another surface has now. What the last strip would have
  // left there has to be the same, and nothing can have started with what was
  // there before the pass instead of with what the strip before left.
  void CheckStripMergeEnd();
  // Every strip-merged render target referenced in the EDRAM ownership stays
  // there, its band `band` being the EDRAM that strip leaves: transfers out of
  // it read that band, and it moves into its ordinary twin only for what
  // can't (MaterializeStripMergeTwin). With carry, the next session's
  // strip-merged render targets start their bands 1 to N-1 with bands 0 to
  // N-2 of the owners of the tiles they first take, read in place: those keys
  // alternate between two render targets (strip_merge_alt), so nothing writes
  // the owner's before then. The backend has ended its passes. Below the
  // frame's bottom, the last band leaves what the band before has.
  void EndStripMerge(uint32_t band, bool carry);
  // Strip `band` (not the last) of an unmerged session ended: what the render
  // targets at the strip surface hold of the EDRAM is copied into band `band`
  // of their strip-merged counterparts, which become the carry the next
  // session's later bands start with, as they would after a merged session.
  // Band 0 replaces any carry there was. False (and no carry is left) if it
  // can't be done, or if the strips don't leave the same ranges to the same
  // render targets. The backend has ended its passes.
  bool SeedStripMergeCarry(const StripMerge::Layout& layout, uint32_t band);
  // The carry is not to be used (the session that seeded it wasn't verified).
  void DropStripMergeCarries() {
    for (auto& [start_tiles, range] : ownership_ranges_) {
      range.strip_merge_carry = RenderTargetKey();
    }
  }
  // A strip-own resolve of the merged first strip, which covers the rows of
  // every strip down to this frame row; 0 otherwise.
  // Its clear (if it clears) covers the bands down to clear_bottom.
  void SetStripMergeResolveBottom(uint32_t bottom, uint32_t clear_bottom = 0) {
    strip_merge_resolve_bottom_ = bottom;
    strip_merge_resolve_clear_bottom_ = clear_bottom;
  }
  // Every strip-merged render target an ended session left in the EDRAM
  // ownership moves into its twin. The backend has ended its passes.
  void MaterializeStripMergeTwins();

 protected:
  RenderTargetCache(const RegisterFile& register_file, const Memory& memory,
                    TraceWriter* trace_writer, uint32_t draw_resolution_scale_x,
                    uint32_t draw_resolution_scale_y,
                    bool extended_edram_supported = false)
      : register_file_(register_file),
        trace_writer_(trace_writer),
        draw_resolution_scale_x_(draw_resolution_scale_x),
        draw_resolution_scale_y_(draw_resolution_scale_y),
        edram_tile_count_(extended_edram_supported &&
                                  cvars::edram_tile_count == "extended"
                              ? xenos::kEdramTileCountMax
                              : xenos::kEdramTileCount),
        draw_extent_estimator_(register_file, memory, trace_writer) {
    assert_not_zero(draw_resolution_scale_x);
    assert_not_zero(draw_resolution_scale_y);
  }

  // Changes the EDRAM size, dropping every render target and what the EDRAM
  // holds. Nothing may still use them, and the implementation replaces its own
  // EDRAM storage.
  void SetEdramTileCount(uint32_t edram_tile_count);

  const RegisterFile& register_file() const { return register_file_; }
  // The CPU-evaluated positions and extent of the draw being updated, for
  // recognizing full-target clear quads.
  DrawExtentEstimator& draw_extent_estimator() {
    return draw_extent_estimator_;
  }

  virtual bool IsGammaFormatHostStorageSeparate() const = 0;

  // Call last in implementation-specific initialization (when things like path
  // are initialized by the implementation).
  void InitializeCommon();
  // May be called from the destructor, or from the implementation shutdown to
  // destroy all render targets before destroying what they depend on in the
  // implementation.
  void DestroyAllRenderTargets(bool shutting_down);
  // Call last in implementation-specific shutdown, also callable from the
  // destructor.
  void ShutdownCommon();

  // For host render targets, implemented via transfer of ownership of EDRAM
  // 80x16-sample tiles between host render targets. When a range is
  // transferred, its data is copied, bit-exactly from the guest's perspective
  // (when dangerous, such as because of non-propagated NaN, primarily in the
  // float16 case, by drawing to an integer view of the render target texture),
  // from the previous host render target to the new one, by drawing rectangles
  // with a pixel shader converting the previous host render target to a guest
  // bit pattern, reinterpreting it in the new format. If depth is emulated with
  // float32, this may lead to loss of data - specifically for depth, both guest
  // format ownership and float32 ownership are tracked, and to let color data
  // overwrite depth data, loading during ownership transfer is done from
  // intersections of the current guest ownership ranges and float32 ownership
  // ranges. Ownership transfer happens when a render target is needed - based
  // on the current viewport; or, if no viewport is available, ownership of the
  // rest of the EDRAM is transferred.

  union RenderTargetKey {
    uint32_t key;
    struct {
      uint32_t base_tiles : xenos::kEdramBaseTilesBits;  // 13
      // At 4x MSAA (2 horizontal samples), max. align(8192 * 2, 80) / 80 = 205.
      // For pitch at 64bpp, multiply by 2 (or use GetPitchTiles).
      uint32_t pitch_tiles_at_32bpp : 8;                          // 21
      xenos::MsaaSamples msaa_samples : xenos::kMsaaSamplesBits;  // 23
      uint32_t is_depth : 1;                                      // 24
      // Ignoring the blending precision.
      uint32_t resource_format : xenos::kRenderTargetFormatBits;  // 28
      // 1 if this render target is kept at native guest resolution because of
      // draw_resolution_scale_threshold. Native and scaled targets at the same
      // base are distinct objects and ownership can be transferred. One bit is
      // enough. The only classes are the global scale and 1x1. Keys never
      // carry arbitrary scales.
      uint32_t scale_native : 1;  // 29
      // The render target's rows are in the next EDRAM addressing period past
      // its base, 64bpp color rows span two. The rows in the first period at
      // the same base are another render target.
      uint32_t next_period : 1;  // 30
      // Strip merge (strip_merge.h): the render target holds every strip of
      // a merged predicated tiling session, a band of rows per strip, in the
      // EDRAM ownership of the first strip's tiles. Only while merging.
      uint32_t strip_merged : 1;  // 31
      // With strip_merged: the second of the key's two strip-merged render
      // targets. A key whose bands the next session's later strips start
      // from alternates between the two, so the previous session's stays
      // unwritten until read (RenderTargetCache::EndStripMerge).
      uint32_t strip_merge_alt : 1;  // 32
    };

    RenderTargetKey() : key(0) { static_assert_size(*this, sizeof(key)); }

    struct Hasher {
      size_t operator()(const RenderTargetKey& render_target_key) const {
        return std::hash<uint32_t>{}(render_target_key.key);
      }
    };
    bool operator==(const RenderTargetKey& other_key) const {
      return key == other_key.key;
    }
    bool operator!=(const RenderTargetKey& other_key) const {
      return !(*this == other_key);
    }

    bool IsEmpty() const {
      // Meaningless when pitch_tiles_at_32bpp == 0, but for comparison
      // purposes, only treat everything being 0 as a special case.
      return key == 0;
    }

    xenos::ColorRenderTargetFormat GetColorFormat() const {
      assert_false(is_depth);
      return xenos::ColorRenderTargetFormat(resource_format);
    }
    xenos::DepthRenderTargetFormat GetDepthFormat() const {
      assert_true(is_depth);
      return xenos::DepthRenderTargetFormat(resource_format);
    }
    bool Is64bpp() const {
      if (is_depth) {
        return false;
      }
      return xenos::IsColorRenderTargetFormat64bpp(GetColorFormat());
    }
    const char* GetFormatName() const {
      return is_depth ? xenos::GetDepthRenderTargetFormatName(GetDepthFormat())
                      : xenos::GetColorRenderTargetFormatName(GetColorFormat());
    }

    static constexpr uint32_t kPitchTilesBits = 9;
    uint32_t GetPitchTiles() const {
      return pitch_tiles_at_32bpp << uint32_t(Is64bpp());
    }
    // The tile index, past the tile count for the tail wrapped around the end
    // of EDRAM and again for the next period, minus the base it's the offset
    // into the render target's rows.
    uint32_t GetNonWrappedTileIndex(uint32_t tile_index,
                                    uint32_t edram_tile_count) const {
      return tile_index + (tile_index < base_tiles ? edram_tile_count : 0) +
             uint32_t(next_period) * edram_tile_count;
    }
    static constexpr uint32_t GetWidth(uint32_t pitch_tiles_at_32bpp,
                                       xenos::MsaaSamples msaa_samples) {
      return pitch_tiles_at_32bpp *
             (xenos::kEdramTileWidthSamples >>
              uint32_t(msaa_samples >= xenos::MsaaSamples::k4X));
    }
    uint32_t GetWidth() const {
      return GetWidth(pitch_tiles_at_32bpp, msaa_samples);
    }

    std::string GetDebugName() const {
      return fmt::format("RT @ {}t, <{}t>, {}xMSAA, {}{}{}{}", base_tiles,
                         GetPitchTiles(), uint32_t(1) << uint32_t(msaa_samples),
                         GetFormatName(), scale_native ? ", native" : "",
                         next_period ? ", next period" : "",
                         strip_merge_alt ? ", strip merged alt"
                         : strip_merged  ? ", strip merged"
                                         : "");
    }
  };

  // The scale this render target is actually created and drawn at.
  uint32_t GetKeyScaleX(RenderTargetKey key) const {
    return key.scale_native ? 1 : draw_resolution_scale_x();
  }
  uint32_t GetKeyScaleY(RenderTargetKey key) const {
    return key.scale_native ? 1 : draw_resolution_scale_y();
  }

  class RenderTarget {
   public:
    virtual ~RenderTarget() = default;
    // Exclusive ownership, plus no point in moving (only allocated via new).
    RenderTarget(const RenderTarget& render_target) = delete;
    RenderTarget& operator=(const RenderTarget& render_target) = delete;
    RenderTarget(RenderTarget&& render_target) = delete;
    RenderTarget& operator=(RenderTarget&& render_target) = delete;
    RenderTargetKey key() const { return key_; }
    // For the cache reusing it at another key of the same shape.
    void SetKey(RenderTargetKey key) { key_ = key; }
    // render_target_use_frame_ of the last update or resolve that got it.
    uint64_t last_use_frame() const { return last_use_frame_; }
    void SetLastUseFrame(uint64_t frame) { last_use_frame_ = frame; }
    // render_target_use_frame_ when it last got tiles with the contents of
    // other render targets, and whether a draw without depth or stencil left
    // those for the next ones to draw over.
    uint64_t takeover_frame() const { return takeover_frame_; }
    bool is_composed() const { return is_composed_; }
    void SetTakeover(uint64_t frame, bool is_composed) {
      takeover_frame_ = frame;
      is_composed_ = is_composed;
    }
    // Unscaled, at most GetRenderTargetHeight.
    uint32_t height() const { return height_; }
    // For a backend that grows it in place.
    void SetHeight(uint32_t height) { height_ = height; }

   protected:
    RenderTarget(RenderTargetKey key, uint32_t height)
        : key_(key), height_(height) {}

   private:
    RenderTargetKey key_;
    uint32_t height_;
    uint64_t last_use_frame_ = 0;
    uint64_t takeover_frame_ = UINT64_MAX;
    bool is_composed_ = false;
  };

  struct Transfer {
    uint32_t start_tiles;
    uint32_t end_tiles;
    RenderTarget* source;
    RenderTarget* host_depth_source;
    Transfer(uint32_t start_tiles, uint32_t end_tiles, RenderTarget* source,
             RenderTarget* host_depth_source)
        : start_tiles(start_tiles),
          end_tiles(end_tiles),
          source(source),
          host_depth_source(host_depth_source) {
      assert_true(start_tiles < end_tiles);
    }
    // Strip merge: the bands of a strip-merged destination the transfer
    // writes, band_count 0 for all of them. A source that isn't strip-merged
    // fills one band per transfer.
    uint8_t band_first = 0;
    uint8_t band_count = 0;
    // For a strip-merged source and host depth source, the band read minus the
    // band written.
    int8_t source_band_shift = 0;
    int8_t host_depth_source_band_shift = 0;
    // The StripDifference flags of the tiles in the source.
    uint8_t source_strip_differences = 0;
    // Appends the transfer, or extends the one it continues.
    static void Append(std::vector<Transfer>& transfers,
                       const Transfer& transfer);
    struct Rectangle {
      uint32_t x_pixels;
      uint32_t y_pixels;
      uint32_t width_pixels;
      uint32_t height_pixels;
    };
    static constexpr uint32_t kMaxRectanglesWithoutCutout = 3;
    static constexpr uint32_t kMaxCutoutBorderRectangles = 4;
    static constexpr uint32_t kMaxRectanglesWithCutout =
        kMaxRectanglesWithoutCutout * kMaxCutoutBorderRectangles;
    // Cutout can be specified for resolve clears - not to transfer areas that
    // will be cleared to a single value anyway.
    static uint32_t GetRangeRectangles(uint32_t start_tiles, uint32_t end_tiles,
                                       RenderTargetKey key,
                                       uint32_t edram_tile_count,
                                       Rectangle* rectangles_out,
                                       const Rectangle* cutout = nullptr) {
      return GetRangeRectangles(start_tiles, end_tiles, key, key.Is64bpp(),
                                edram_tile_count, rectangles_out, cutout);
    }
    // is_64bpp is the host layout, which Metal widens for k_8_8_8_8_GAMMA.
    static uint32_t GetRangeRectangles(uint32_t start_tiles, uint32_t end_tiles,
                                       RenderTargetKey key, bool is_64bpp,
                                       uint32_t edram_tile_count,
                                       Rectangle* rectangles_out,
                                       const Rectangle* cutout = nullptr);
    uint32_t GetRectangles(RenderTargetKey key, uint32_t edram_tile_count,
                           Rectangle* rectangles_out,
                           const Rectangle* cutout = nullptr) const {
      return GetRangeRectangles(start_tiles, end_tiles, key, edram_tile_count,
                                rectangles_out, cutout);
    }
    uint32_t GetRectangles(RenderTargetKey key, bool is_64bpp,
                           uint32_t edram_tile_count, Rectangle* rectangles_out,
                           const Rectangle* cutout = nullptr) const {
      return GetRangeRectangles(start_tiles, end_tiles, key, is_64bpp,
                                edram_tile_count, rectangles_out, cutout);
    }
    bool AreSourcesSame(const Transfer& other_transfer) const {
      return source == other_transfer.source &&
             host_depth_source == other_transfer.host_depth_source &&
             band_first == other_transfer.band_first &&
             band_count == other_transfer.band_count &&
             source_band_shift == other_transfer.source_band_shift &&
             host_depth_source_band_shift ==
                 other_transfer.host_depth_source_band_shift &&
             source_strip_differences ==
                 other_transfer.source_strip_differences;
    }

   private:
    // For its banded GetRangeRectangles.
    friend class RenderTargetCache;
    static uint32_t AddRectangle(const Rectangle& rectangle,
                                 Rectangle* rectangles_out,
                                 const Rectangle* cutout = nullptr);
  };

  union HostDepthStoreRectangleConstant {
    uint32_t constant;
    struct {
      // - 1 because the maximum is 0x1FFF / 8, not 0x2000 / 8.
      uint32_t x_pixels_div_8 : xenos::kResolveSizeBits - 1 -
          xenos::kResolveAlignmentPixelsLog2;
      uint32_t y_pixels_div_8 : xenos::kResolveSizeBits - 1 -
          xenos::kResolveAlignmentPixelsLog2;
      uint32_t width_pixels_div_8_minus_1 : xenos::kResolveSizeBits - 1 -
          xenos::kResolveAlignmentPixelsLog2;
    };
    HostDepthStoreRectangleConstant() : constant(0) {
      static_assert_size(*this, sizeof(constant));
    }
  };

  union HostDepthStoreRenderTargetConstant {
    uint32_t constant;
    struct {
      uint32_t pitch_tiles : xenos::kEdramPitchTilesBits;
      uint32_t resolution_scale_x : 3;
      uint32_t resolution_scale_y : 3;
      // Whether 2x MSAA is supported natively rather than through 4x.
      uint32_t msaa_2x_supported : 1;
    };
    HostDepthStoreRenderTargetConstant() : constant(0) {
      static_assert_size(*this, sizeof(constant));
    }
  };

  struct HostDepthStoreConstants {
    HostDepthStoreRectangleConstant rectangle;
    HostDepthStoreRenderTargetConstant render_target;
  };

 public:
  struct ResolveCopyDumpRectangle {
    RenderTarget* render_target;
    // If rows == 1:
    //   Row row_first span:
    //     [row_first_start, row_last_end)
    // If rows > 1:
    //   Row row_first + row span:
    //     [row_first_start, row_length_used)
    //   Rows [row_first + 1, row_first + rows - 1) span:
    //     [row * pitch, row * pitch + row_length_used)
    //   Row row_first + rows - 1 span:
    //     [row * pitch, row * pitch + row_last_end)
    uint32_t row_first;
    uint32_t rows;
    uint32_t row_first_start;
    uint32_t row_last_end;
    ResolveCopyDumpRectangle(RenderTarget* render_target, uint32_t row_first,
                             uint32_t rows, uint32_t row_first_start,
                             uint32_t row_last_end)
        : render_target(render_target),
          row_first(row_first),
          rows(rows),
          row_first_start(row_first_start),
          row_last_end(row_last_end) {}
    struct Dispatch {
      // Base plus offset may exceed the EDRAM tile count in case of EDRAM
      // addressing wrapping.
      uint32_t offset;
      uint32_t width_tiles;
      uint32_t height_tiles;
    };
    static constexpr uint32_t kMaxDispatches = 3;
    // Calls add(row, x, width, height) for each part, in tiles.
    template <typename Add>
    void ForEachPart(uint32_t row_length_used, Add add) const {
      if (!rows) {
        return;
      }
      // If the first and / or the last rows have the same X spans as the middle
      // part, merge them with it.
      if (rows == 1) {
        add(row_first, row_first_start, row_last_end - row_first_start, 1);
        return;
      }
      uint32_t mid_row_first = row_first;
      uint32_t mid_rows = rows;
      if (row_first_start) {
        add(row_first, row_first_start, row_length_used - row_first_start, 1);
        ++mid_row_first;
        --mid_rows;
      }
      const bool last_shorter = row_last_end != row_length_used;
      mid_rows -= last_shorter;
      if (mid_rows) {
        add(mid_row_first, 0, row_length_used, mid_rows);
      }
      if (last_shorter) {
        add(row_first + rows - 1, 0, row_last_end, 1);
      }
    }
    uint32_t GetDispatches(uint32_t pitch_tiles, uint32_t row_length_used,
                           Dispatch* dispatches_out) const {
      uint32_t dispatch_count = 0;
      ForEachPart(row_length_used, [&](uint32_t row, uint32_t x, uint32_t width,
                                       uint32_t height) {
        dispatches_out[dispatch_count++] = {row * pitch_tiles + x, width,
                                            height};
      });
      return dispatch_count;
    }
    // A dispatch with the tile of the render target its first tile is, counted
    // like GetNonWrappedTileIndex. The rest of its tiles follow that one.
    struct SourceDispatch : Dispatch {
      uint32_t source_first_tile;
    };
    // The tile at the render target's base can split one dispatch into four.
    static constexpr uint32_t kMaxSourceDispatches = kMaxDispatches + 3;
    // GetDispatches for a dump from base_tiles, split where the render target's
    // tiles start over: the tile at its base comes after its last one there.
    uint32_t GetSourceDispatches(uint32_t base_tiles, uint32_t pitch_tiles,
                                 uint32_t row_length_used,
                                 uint32_t edram_tile_count,
                                 SourceDispatch* dispatches_out) const;
    uint32_t GetTileCount(uint32_t row_length_used) const {
      if (!rows) {
        return 0;
      }
      if (rows == 1) {
        return row_last_end - row_first_start;
      }
      return (row_length_used - row_first_start) +
             (rows - 2) * row_length_used + row_last_end;
    }
  };

 protected:
  // Whether a resolve could read the host render targets straight into shared
  // memory, skipping the dump to the EDRAM buffer and the copy back out of it,
  // and if not, what stands in the way.
  enum class DirectResolveEligibility : uint32_t {
    kEligible,
    // The EDRAM buffer holds the real data rather than being resolve scratch.
    kNotHostRenderTargets,
    // The copy converts formats, which the direct shaders don't reproduce.
    kConvertingCopyShader,
    // No render target owns any of the source tiles.
    kNoOwnership,
    // A source render target's tile layout differs from the one the resolve
    // reads EDRAM with, so its bits only line up after the round trip.
    kSourceLayoutMismatch,
    // Part of the source span is owned by no render target - the round trip
    // copies whatever EDRAM already holds there.
    kPartialOwnership,
  };

  virtual uint32_t GetMaxRenderTargetWidth() const = 0;
  virtual uint32_t GetMaxRenderTargetHeight() const = 0;

  // Returns the maximum height of a render target that can be created, taking
  // guest and host limits into account. EDRAM base and 32bpp/64bpp are not
  // taken into account, the same height limit is used for all render targets,
  // so the implementation can freely disable individual render targets and let
  // the other ones use the newly available space without restarting the whole
  // render pass, as long as the bound render targets are tall enough for the
  // draw (on Vulkan, the actually used height is specified in VkFramebuffer).
  uint32_t GetRenderTargetHeight(uint32_t pitch_tiles_at_32bpp,
                                 xenos::MsaaSamples msaa_samples) const;

  virtual RenderTarget* CreateRenderTarget(RenderTargetKey key,
                                           uint32_t height) = 0;
  // Replaces the source with a taller render target with the transfers copied
  // into it, destroying the source once the GPU is done with it, or grows it in
  // place. Returns nullptr and keeps the source if failed.
  virtual RenderTarget* GrowRenderTarget(
      RenderTarget* source, uint32_t height,
      const std::vector<Transfer>& transfers) = 0;
  // Whether the implementation still references the render target outside of
  // the common code.
  virtual bool CanReuseRenderTarget(const RenderTarget& render_target) const {
    return true;
  }
  // For the implementation to update what depends on the key of a render
  // target given a new one by ReuseRenderTarget.
  virtual void RenderTargetReused(RenderTarget& render_target,
                                  RenderTargetKey old_key) {}
  // For the implementation to drop what refers to a render target about to be
  // destroyed while the others stay. CanReuseRenderTarget is true for it.
  virtual void RenderTargetRemoved(RenderTarget& render_target) {}

  // Whether depth buffer is encoded differently on the host, thus after
  // aliasing naively, precision may be lost - host depth must only be
  // overwritten if the new guest value is different than the current host depth
  // when converted to the guest format (this catches the usual case of
  // overwriting the depth buffer for clearing it mostly). 534507D6 intro
  // cutscene, for example, has a good example of corruption that happens if
  // this is not handled - the upper 1280x384 pixels are rendered in a very
  // "striped" way if the depth precision is lost (if this is made always return
  // false).
  virtual bool IsHostDepthEncodingDifferent(
      xenos::DepthRenderTargetFormat format) const = 0;

  // A rectangle writing constant depth, stencil or both through a 4x view of
  // tiles a 1x or 2x depth render target of the same format, base and pitch
  // owns, as a write to the owner.
  struct DepthClearRetarget {
    RenderTarget* owner = nullptr;
    // In the owner's pixels, every sample of them.
    Transfer::Rectangle rectangle = {};
    // The 24 guest depth bits every sample in the rectangle gets, and the
    // stencil bits under the write mask.
    bool write_depth = false;
    uint32_t guest_depth = 0;
    bool write_stencil = false;
    uint32_t stencil_value = 0;
    uint32_t stencil_write_mask = 0;
    // A non-zero length if an 8_8_8_8 alias of the owner holds the tiles: the
    // owner takes them back first (ChangeOwnership of these tiles, relative to
    // its base: whole rows, all inside the rectangle), getting only the
    // stencil from the alias, since the rectangle rewrites all of their depth.
    // A strip-merged owner takes them before its first draw of the session,
    // with all they hold: the first band what the EDRAM has, the others their
    // carry.
    uint32_t take_start_tiles = 0;
    uint32_t take_length_tiles = 0;
    // A strip-merged owner gets the rectangle in each of its bands,
    // band_rows of its pixels apart, or in the first alone if only the first
    // strip draws it.
    uint32_t band_count = 1;
    uint32_t band_rows = 0;
  };
  // Writes them, keeping what isn't written and everything outside the
  // rectangle.
  // False if the backend can't right now: the draw is then done as usual.
  virtual bool PerformDepthClearRetarget(const DepthClearRetarget& retarget) {
    return false;
  }
  // For PerformDepthClearRetarget with take_length_tiles: gives the owner the
  // tiles it takes, appending the transfers into it.
  void TakeDepthClearRetargetTiles(const DepthClearRetarget& retarget,
                                   std::vector<Transfer>& transfers_out);

  void ResetAccumulatedRenderTargets() {
    are_accumulated_render_targets_valid_ = false;
  }

  // Strip merge: performs transfers into one render target for
  // MaterializeStripMergeTwin. Backends without strip merging never get called.
  virtual void PerformStripMergeTransfers(
      RenderTarget* dest, const std::vector<Transfer>& transfers) {}
  StripMerge* strip_merge() const { return strip_merge_; }
  // Strip merge: a resolve reads the owners of its tiles in the EDRAM's rows,
  // so the render targets an ended session left owning some move into their
  // twins first.
  void MaterializeStripMergeTwinsInResolve(uint32_t base, uint32_t row_length,
                                           uint32_t rows, uint32_t pitch);
  // Merging, the transfers of the draw just updated: another surface that
  // takes tiles from a strip-merged render target gets the first strip's rows
  // of them alone, so what the later strips would have drawn there can't come
  // back from it, nor what a draw placed in the frame did there, nor what the
  // first strip started with. Fails the session if a band other than the first
  // would, but for a clear every strip draws (StripMergeClear). The draw
  // overwrites the pixels of the rectangle in the render targets of the mask
  // (bit 0 depth).
  void CheckStripMergeTransfers(uint32_t overwritten_mask,
                                const Transfer::Rectangle& overwritten);
  // Before it: whether any of the render targets has, or takes in the transfers
  // of the draw just updated, what the first strip started with.
  bool TookStripMergeFirstStripStart(RenderTarget* const* render_targets) const;
  // Merging, a clear quad that every strip draws the same into a render target
  // at another surface, and that nothing has changed since: D3D clears most of
  // the strip surface through one with more samples (454108E6).
  struct StripMergeClear {
    // The pixels of the render target it overwrote every sample of, and all it
    // may have written any of.
    Transfer::Rectangle covered;
    Transfer::Rectangle touched;
    // The strip-merged render target the tiles were taken from for its draw,
    // and which ones (start and end), but for those covered whole.
    RenderTargetKey taken_from;
    std::vector<std::pair<uint32_t, uint32_t>> taken;
  };
  virtual const StripMergeClear* FindStripMergeClear(
      const RenderTarget& render_target) const {
    return nullptr;
  }
  // The pixels a quad with these edges writes any sample of at most.
  static Transfer::Rectangle GetTouchedRectangle(float left, float top,
                                                 float right, float bottom);
  // The clear for a render target of the draw just updated, given the pixels
  // it overwrites and touches.
  StripMergeClear GetStripMergeClear(const RenderTarget& render_target,
                                     const std::vector<Transfer>& transfers,
                                     const Transfer::Rectangle& covered,
                                     const Transfer::Rectangle& touched) const;
  // Leaves in a transfer from a render target with such a clear into a later
  // band of dest what the band's strip has drawn there too, the tiles covered
  // whole. The tiles the clear left alone are still in the band, if they came
  // from there. False if there are others.
  static bool TakeStripMergeClear(const StripMergeClear& clear,
                                  RenderTargetKey source_key,
                                  const RenderTarget* dest,
                                  uint32_t edram_tile_count,
                                  const Transfer& transfer,
                                  std::vector<Transfer>& transfers_out);
  // Learning and merging, a resolve every strip does: it must not read what
  // the strips draw, at their surface or copied from it to another one, as
  // each strip would have resolved its own rows.
  void CheckStripMergeSharedResolve(uint32_t base, uint32_t row_length,
                                    uint32_t rows, uint32_t pitch) const;
  uint32_t strip_merge_resolve_bottom() const {
    return strip_merge_resolve_bottom_;
  }
  uint32_t strip_merge_resolve_clear_bottom() const {
    return strip_merge_resolve_clear_bottom_;
  }
  // The band shape of strip-merged render targets, count 0 before any.
  struct StripMergeBands {
    uint32_t count = 0;
    uint32_t tile_rows = 0;
  };
  StripMergeBands strip_merge_bands_;
  uint32_t GetStripMergeBandRows(RenderTargetKey key) const {
    return strip_merge_bands_.tile_rows *
           (xenos::kEdramTileHeightSamples >>
            uint32_t(key.msaa_samples >= xenos::MsaaSamples::k2X));
  }
  uint32_t GetStripMergeBandTiles(RenderTargetKey key) const {
    return strip_merge_bands_.tile_rows * key.GetPitchTiles();
  }
  // Whether a later strip still starts with tiles of it.
  bool IsStripMergeCarried(const RenderTarget& render_target) const {
    const RenderTargetKey key = render_target.key();
    return key.strip_merged &&
           std::any_of(ownership_ranges_.cbegin(), ownership_ranges_.cend(),
                       [key](const auto& range_pair) {
                         return range_pair.second.strip_merge_carry == key;
                       });
  }
  // Whether anything of the range is outside the cutout, in any of the bands of
  // a strip-merged key.
  bool IsRangeOutside(uint32_t start_tiles, uint32_t end_tiles,
                      RenderTargetKey key,
                      const Transfer::Rectangle& cutout) const;
  RenderTarget* const* last_update_accumulated_render_targets() const {
    assert_true(GetPath() == Path::kHostRenderTargets);
    return last_update_accumulated_render_targets_;
  }
  // May have null for those that couldn't be created.
  const auto& render_targets() const { return render_targets_; }
  // Binds another one compatible with those of the last update, or none.
  void SetAccumulatedRenderTarget(uint32_t index, RenderTarget* render_target) {
    last_update_accumulated_render_targets_[index] = render_target;
  }

  const std::vector<Transfer>* last_update_transfers() const {
    assert_true(GetPath() == Path::kHostRenderTargets);
    return last_update_transfers_;
  }
  std::vector<Transfer>* last_update_transfers() {
    assert_true(GetPath() == Path::kHostRenderTargets);
    return last_update_transfers_;
  }

  HostDepthStoreRenderTargetConstant GetHostDepthStoreRenderTargetConstant(
      uint32_t pitch_tiles, bool msaa_2x_supported) const {
    HostDepthStoreRenderTargetConstant constant;
    constant.pitch_tiles = pitch_tiles;
    // 3 bits for each.
    assert_true(draw_resolution_scale_x() <= 7);
    assert_true(draw_resolution_scale_y() <= 7);
    constant.resolution_scale_x = draw_resolution_scale_x();
    constant.resolution_scale_y = draw_resolution_scale_y();
    constant.msaa_2x_supported = uint32_t(msaa_2x_supported);
    return constant;
  }
  void GetHostDepthStoreRectangleInfo(
      const Transfer::Rectangle& transfer_rectangle,
      xenos::MsaaSamples msaa_samples,
      HostDepthStoreRectangleConstant& rectangle_constant_out,
      uint32_t& group_count_x_out, uint32_t& group_count_y_out) const;

  // Returns mappings between ranges within the specified tile rectangle (not
  // render target texture rectangle - textures may have any pitch they need)
  // from ResolveInfo::GetCopyEdramTileSpan and render targets owning them to
  // rectangles_out.
  void GetResolveCopyRectanglesToDump(
      uint32_t base, uint32_t row_length, uint32_t rows, uint32_t pitch,
      std::vector<ResolveCopyDumpRectangle>& rectangles_out) const;

  // True if everything owning the resolve source region is native scale, in
  // which case the resolve can be done at 1x1 into shared memory instead of
  // duplicating pixels into the scaled layout (which ruins linear filtering).
  // Decided from actual ownership rather than resolve dimensions since one
  // range can span both classes.
  bool IsResolveSourceNativeOnly(uint32_t base, uint32_t row_length,
                                 uint32_t rows, uint32_t pitch) const;

  // copy_shader is the one ResolveInfo::GetCopyShader picked for this resolve.
  // Both destination layouts are covered - the caller decides which by what it
  // binds and by EdramDumpShaderKey::native_layout.
  DirectResolveEligibility GetDirectResolveEligibility(
      const draw_util::ResolveInfo& resolve_info,
      draw_util::ResolveCopyShaderIndex copy_shader) const;

  // Calls the function with every rectangle of the render target with the key,
  // in its pixels at 1x resolution scale, that it holds in any ownership role,
  // and whether it has the latest contents of the tiles. A strip-merged one has
  // a single rectangle with all it holds.
  template <typename Function>
  void ForEachOwnedRectangle(RenderTargetKey key, Function function) const {
    if (key.strip_merged) {
      if (const uint32_t rows = GetStripMergedOwnedRows(key)) {
        function(Transfer::Rectangle{0, 0, key.GetWidth(), rows}, true);
      }
      return;
    }
    for (const auto& [start_tiles, range] : ownership_ranges_) {
      const bool is_latest = range.render_target == key;
      if (!is_latest && range.depth_bits_target != key &&
          range.host_depth_render_target_unorm24 != key &&
          range.host_depth_render_target_float24 != key) {
        continue;
      }
      // The render target's EDRAM addressing wraps at its base.
      const uint32_t before_base =
          std::min(range.end_tiles, uint32_t(key.base_tiles));
      const uint32_t after_base =
          std::max(start_tiles, uint32_t(key.base_tiles));
      Transfer::Rectangle rectangles[2 * Transfer::kMaxRectanglesWithoutCutout];
      uint32_t rectangle_count = 0;
      if (start_tiles < before_base) {
        rectangle_count += Transfer::GetRangeRectangles(
            start_tiles, before_base, key, edram_tile_count_, rectangles);
      }
      if (after_base < range.end_tiles) {
        rectangle_count += Transfer::GetRangeRectangles(
            after_base, range.end_tiles, key, edram_tile_count_,
            rectangles + rectangle_count);
      }
      for (uint32_t i = 0; i < rectangle_count; ++i) {
        function(rectangles[i], is_latest);
      }
    }
  }

  // Sets up the needed render targets and transfers to perform a clear in a
  // resolve operation via a host render target clear. resolve_info is expected
  // to be obtained via draw_util::GetResolveInfo. Returns whether any clears
  // need to be done (false in both empty and error cases).
  // TODO(Triang3l): Try to defer clears until the first draw in the next pass
  // (if it uses one or both render targets being cleared) for tile-based GPUs.
  bool PrepareHostRenderTargetsResolveClear(
      const draw_util::ResolveInfo& resolve_info,
      Transfer::Rectangle& clear_rectangle_out,
      RenderTarget*& depth_render_target_out,
      std::vector<Transfer>& depth_transfers_out,
      RenderTarget*& color_render_target_out,
      std::vector<Transfer>& color_transfers_out);

  // For restoring EDRAM contents from frame traces, obtains or creates a render
  // target at base 0 with of 1280 (only 1 sample and color because copying
  // between MSAA render targets and buffers is not possible in Direct3D 12, and
  // depth may require additional format conversions, not needed really) and
  // transfers ownership of the entire EDRAM to that render target. If a
  // full-EDRAM render target can't be created (for instance, due to size
  // limitations on the host), nullptr is returned.
  RenderTarget* PrepareFullEdram1280xRenderTargetForSnapshotRestoration(
      xenos::ColorRenderTargetFormat color_format);

  // EDRAM snapshot readback, backing InitializeTrace*Downloads. The defaults
  // leave a backend without snapshot support.

  // Transfers every host render target into the implementation's EDRAM buffer,
  // only called on the host render target path.
  virtual void DumpAllRenderTargetsToEdram() {}
  // Allocates the host-visible destination if needed and records a copy of the
  // whole EDRAM buffer into it. Returns whether the copy was recorded.
  virtual bool BeginEdramSnapshotReadback() { return false; }
  // edram_size_bytes() of readback data, or nullptr if it can't be mapped. Only
  // valid once the submission holding the copy has completed.
  virtual const void* MapEdramSnapshotReadback() { return nullptr; }
  // Unmaps and releases what BeginEdramSnapshotReadback allocated.
  virtual void EndEdramSnapshotReadback() {}

  // For pixel shader interlock.

  virtual void RequestPixelShaderInterlockBarrier() {}

  // To be called by the implementation when interlocked writes to all of the
  // EDRAM memory are committed with a memory barrier.
  void PixelShaderInterlockFullEdramBarrierPlaced();

  // Whether a 7e3 to 8_8_8_8 in-place reuse should decode (HDR float to LDR
  // unorm) rather than bit-reinterpret. Reinterpreting is hardware-accurate, so
  // decoding applies only where those bytes are actually seen, a matched
  // same-base/pitch/MSAA reuse into a render target of the last update whose
  // blending reads the destination. Everything else stays bit-exact.
  bool IsTransferValueConverted7e3And8888(RenderTargetKey source,
                                          RenderTargetKey dest) const;

  // Logs one round of EDRAM ownership transfers.
  void LogTransfers(uint32_t render_target_count,
                    RenderTarget* const* render_targets,
                    const std::vector<Transfer>* render_target_transfers,
                    const Transfer::Rectangle* resolve_clear_rectangle) const;

 private:
  const RegisterFile& register_file_;
  TraceWriter* trace_writer_;
  uint32_t draw_resolution_scale_x_;
  uint32_t draw_resolution_scale_y_;
  uint32_t edram_tile_count_;

  DrawExtentEstimator draw_extent_estimator_;

  // For host render targets.

  // A key in the ownership, compared as the key alone.
  struct RangeOwner {
    RenderTargetKey key;
    // For a strip-merged render target of an ended session, the band holding
    // what the EDRAM has in the range (EndStripMerge), -1 for any other.
    int8_t ended_band = -1;
    RangeOwner(RenderTargetKey key) : key(key) {}
    operator RenderTargetKey() const { return key; }
    bool operator==(RenderTargetKey other_key) const {
      return key == other_key;
    }
    bool operator!=(RenderTargetKey other_key) const {
      return key != other_key;
    }
  };

  // Strip merge: how what an ordinary render target has in tiles during a
  // session differs from what each of the strips would find there.
  enum StripDifference : uint8_t {
    // The first strip's rows alone: taken from a strip-merged one, or drawn by
    // the first strip alone.
    kStripDifferenceFirstRows = 1 << 0,
    // Drawn at one place in the frame (StripMerge::DrawPlan::is_placed).
    kStripDifferencePlaced = 1 << 1,
    // Taken ahead of the strip-merged ones: around what was drawn, what the
    // first strip started with, where a later one would have found the carry.
    kStripDifferenceFirstStart = 1 << 2,
    // Every band took the tiles as they were before the pass, for want of a
    // carry. The only one that also stays with strip-merged ones.
    kStripDifferenceNoCarry = 1 << 3,
  };

  struct OwnershipRange {
    uint32_t end_tiles;
    // Need to store keys, not pointers to render targets themselves, because
    // ownership transfer is also what's used to determine when to place
    // barriers with pixel shader interlock, and in this case there are no host
    // render targets.
    // Render target this range is last used by.
    RangeOwner render_target;
    // Host target containing the current depth bits (8:31).
    // Stencil-only color writes leave it current.
    RangeOwner depth_bits_target;
    // Last host-side depth render targets that used this range even if it has
    // been used by a different render target since then, only used if the
    // respective format has a different encoding on the host. They are tracked
    // separately, overwritten if the host value converted to the guest format
    // becomes out of sync with the guest value. Even if the host uses float32
    // to emulate both unorm24 and float24 (Vulkan on AMD), the unorm24 and
    // float24 render targets are tracked separately from each other, so
    // switching between unorm24 and float24 for the same depth data (clearing
    // of most render targets is done through unorm24 without a viewport - very
    // common) is not destructive as well (f32tof24(host_f32) == guest_f24 does
    // not imply f32tou24(host_f32) == guest_u24, thus aliasing float24 with
    // unorm24 through the same float32 buffer will drop the precision of the
    // float32 value to that of an unorm24 with a totally wrong value). If the
    // range hasn't been used yet (render_target.IsEmpty() == true), these are
    // empty too.
    RangeOwner host_depth_render_target_unorm24;
    RangeOwner host_depth_render_target_float24;
    // Strip merge: the carry, the strip-merged render target of the previous
    // session whose bands the later strips start with. Until this one claims
    // the tiles.
    RenderTargetKey strip_merge_carry;
    uint8_t strip_differences = 0;
    OwnershipRange(uint32_t end_tiles, RenderTargetKey render_target,
                   RenderTargetKey host_depth_render_target_unorm24,
                   RenderTargetKey host_depth_render_target_float24)
        : end_tiles(end_tiles),
          render_target(render_target),
          depth_bits_target(render_target),
          host_depth_render_target_unorm24(host_depth_render_target_unorm24),
          host_depth_render_target_float24(host_depth_render_target_float24) {}
    const RangeOwner& GetHostDepthRenderTarget(
        xenos::DepthRenderTargetFormat resource_format) const {
      assert_true(
          resource_format == xenos::DepthRenderTargetFormat::kD24S8 ||
              resource_format == xenos::DepthRenderTargetFormat::kD24FS8,
          "Illegal resource format");
      return resource_format == xenos::DepthRenderTargetFormat::kD24S8
                 ? host_depth_render_target_unorm24
                 : host_depth_render_target_float24;
    }
    RangeOwner& GetHostDepthRenderTarget(
        xenos::DepthRenderTargetFormat resource_format) {
      return const_cast<RangeOwner&>(
          const_cast<const OwnershipRange*>(this)->GetHostDepthRenderTarget(
              resource_format));
    }
    bool IsOwnedBy(RenderTargetKey key,
                   bool host_depth_encoding_different) const {
      if (render_target != key) {
        // Last time used for something else. If it's a depth render target with
        // different host depth encoding, might have been overwritten by color,
        // or by a depth render target of a different format.
        return false;
      }
      if (host_depth_encoding_different && !key.is_depth &&
          GetHostDepthRenderTarget(key.GetDepthFormat()) != key) {
        // Depth encoding is the same, but different addressing is needed.
        return false;
      }
      return true;
    }
    std::array<RangeOwner*, 4> GetOwners() {
      return {&render_target, &depth_bits_target,
              &host_depth_render_target_unorm24,
              &host_depth_render_target_float24};
    }
    bool AreOwnersSame(const OwnershipRange& other_range) const {
      auto is_same = [](const RangeOwner& a, const RangeOwner& b) {
        return a == b && a.ended_band == b.ended_band;
      };
      return is_same(render_target, other_range.render_target) &&
             is_same(depth_bits_target, other_range.depth_bits_target) &&
             is_same(host_depth_render_target_unorm24,
                     other_range.host_depth_render_target_unorm24) &&
             is_same(host_depth_render_target_float24,
                     other_range.host_depth_render_target_float24) &&
             strip_merge_carry == other_range.strip_merge_carry &&
             strip_differences == other_range.strip_differences;
    }
  };

  xenos::ColorRenderTargetFormat GetColorResourceFormat(
      xenos::ColorRenderTargetFormat format) const {
    if (format == xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA &&
        !IsGammaFormatHostStorageSeparate()) {
      return xenos::ColorRenderTargetFormat::k_8_8_8_8;
    }
    return xenos::GetStorageColorFormat(format);
  }

  // The render targets of merged strips always have all their bands. Without
  // allow_reuse, never another key's render target: for one made while gathered
  // transfers may still read such.
  RenderTarget* GetOrCreateRenderTarget(RenderTargetKey key,
                                        uint32_t minimum_height,
                                        bool allow_reuse = true);
  // Some titles place the same surfaces at changing EDRAM bases, so rather than
  // creating a render target per base, gives the key to the least recently used
  // render target of the same host width and format, at least minimum_height
  // tall, that holds no EDRAM data and hasn't been used in the last few frames.
  // Returns nullptr if there's none.
  RenderTarget* ReuseRenderTarget(RenderTargetKey key, uint32_t minimum_height);

  // Checks if changing ownership of the range to the specified render target
  // would require transferring data - primarily for barrier placement on the
  // pixel shader interlock path (where transfers do not involve copying, but
  // barriers are still needed before accessing ranges written before the
  // barrier and addressed by different target-independent rasterization pixel
  // positions.
  bool WouldOwnershipChangeRequireTransfers(RenderTargetKey dest,
                                            uint32_t start_tiles_base_relative,
                                            uint32_t length_tiles) const;
  bool IsHostDepthCurrent(RenderTargetKey depth_target,
                          uint32_t start_tiles_base_relative,
                          uint32_t length_tiles) const;
  // Updates ownership_ranges_, adds the transfers needed for the ownership
  // change to transfers_append_out if it's not null. If keep_depth_bits is true
  // the existing depth bits target is preserved.
  void ChangeOwnership(
      RenderTargetKey dest, uint32_t start_tiles_base_relative,
      uint32_t length_tiles, std::vector<Transfer>* transfers_append_out,
      const Transfer::Rectangle* resolve_clear_cutout = nullptr,
      bool keep_depth_bits = false);
  // Calls the function with the key of every render target owning an EDRAM
  // range, holding the only copy of its tiles, or of a strip merge carry,
  // possibly repeatedly for one.
  template <typename Function>
  void ForEachEdramOwner(Function function) const {
    for (const auto& ownership_range_pair : ownership_ranges_) {
      const OwnershipRange& range = ownership_range_pair.second;
      for (const RenderTargetKey owner : std::initializer_list<RenderTargetKey>{
               range.render_target, range.depth_bits_target,
               range.host_depth_render_target_unorm24,
               range.host_depth_render_target_float24,
               range.strip_merge_carry}) {
        if (!owner.IsEmpty()) {
          function(owner);
        }
      }
    }
  }

  // If failed to create, may contain nullptr to prevent attempting to create a
  // render target twice.
  std::unordered_map<RenderTargetKey, RenderTarget*, RenderTargetKey::Hasher>
      render_targets_;

  // Render targets used fewer frames ago aren't reused, so surfaces alternating
  // between EDRAM bases every frame keep a render target for each, and one
  // update or resolve clear doesn't reuse a render target it has already got.
  static constexpr uint64_t kRenderTargetReuseUnusedFrames = 4;
  uint64_t render_target_use_frame_ = 0;
  // Keys of the render targets owning EDRAM ranges, gathered for reuse.
  std::vector<RenderTargetKey> reuse_owners_;
  // Temporary storage for GetOrCreateRenderTarget.
  std::vector<Transfer> grow_transfers_;

  // Map of host render targets currently containing the most up-to-date version
  // of the tile. Has no gaps, unused parts are represented by empty render
  // target keys.
  // TODO(Triang3l): Pool allocator (or a custom red-black tree with one even),
  // since standard containers use dynamic allocation for elements, though
  // changes to this throughout a frame are pretty rare.
  std::map<uint32_t, OwnershipRange> ownership_ranges_;
  // Changes with every change of an owner in ownership_ranges_.
  uint64_t ownership_changes_ = 0;
  // The claims of the last draws, by render target slot. The same claim again
  // changes nothing while no owner has changed since.
  struct OwnershipClaim {
    RenderTargetKey render_target;
    uint32_t start_tiles = 0;
    uint32_t length_tiles = 0;
    bool keep_depth_bits = false;
    // StripMerge::DrawPlan::keeps_carries.
    bool keeps_carries = false;
    uint64_t ownership_changes = 0;
  };
  OwnershipClaim last_update_claims_[1 + xenos::kMaxColorRenderTargets];
  // PA_SC_WINDOW_OFFSET of the last interlock draw with the offset in the
  // EDRAM bases, 0 for one with it in the viewport, UINT32_MAX after a full
  // barrier. Bits 15 and 31 aren't used.
  uint32_t interlock_last_window_offset_ = UINT32_MAX;
  // Tiles with the window offset kept in the viewport, the offset with the
  // surface pitch and MSAA, with the last frame a draw was at them.
  struct WindowOffsetKeptInViewport {
    uint32_t window_offset;
    uint32_t surface_pitch;
    xenos::MsaaSamples msaa_samples;
    uint64_t frame;
  };
  std::vector<WindowOffsetKeptInViewport> window_offsets_kept_in_viewport_;

  // Render targets actually used by the draw call with the last successful
  // update. 0 is depth, color starting from 1, nullptr if not bound.
  // Only valid for non-pixel-shader-interlock paths.
  RenderTarget*
      last_update_used_render_targets_[1 + xenos::kMaxColorRenderTargets] = {};
  // Keys of the color render targets of the last successful update whose
  // blending reads the destination, empty for the other slots. Cleared for
  // transfers gathered outside a draw, like before a resolve clear.
  RenderTargetKey
      last_update_blend_reading_color_rts_[xenos::kMaxColorRenderTargets];
  // Records the render target the last update draws into (the first bound
  // color one, else depth) as drawn in `frame` and returns whether it was also
  // drawn in one of the kDrawTargetRecurringFrames frames before. That tells a
  // pass redrawn every frame from a one-off render to a texture. True with no
  // render target, as nothing is kept then.
  static constexpr uint64_t kDrawTargetRecurringFrames = 4;
  bool TrackLastUpdateDrawTarget(uint64_t frame);
  // Whether the last update's render target is at most
  // kDrawTargetSmallPitchTiles wide (160 pixels without MSAA). That's generated
  // data like impostors or lookup tables, often kept past the frame even when
  // redrawn every frame (4541094A's tree impostors).
  static constexpr uint32_t kDrawTargetSmallPitchTiles = 2;
  bool IsLastUpdateDrawTargetSmall() const {
    return !last_update_draw_target_.IsEmpty() &&
           last_update_draw_target_.pitch_tiles_at_32bpp <=
               kDrawTargetSmallPitchTiles;
  }
  // See TrackLastUpdateDrawTarget.
  RenderTargetKey last_update_draw_target_;
  // Where the resolves of the last kDrawTargetRecurringFrames frames and of
  // this one wrote, by frame.
  std::deque<std::pair<uint64_t, ResolveDestination>> recent_resolves_;

  // See SetDepthClearRetargetCandidate.
  bool GetDepthClearRetarget(reg::RB_DEPTHCONTROL normalized_depth_control,
                             RenderTargetKey draw_key, uint32_t length_tiles,
                             uint32_t height_used,
                             DepthClearRetarget& retarget_out);
  bool depth_clear_retarget_candidate_ = false;
  // The render target the last Update wrote the clear into instead.
  RenderTarget* last_update_depth_clear_owner_ = nullptr;
  // The 4x view of the last retargeted clear until the next draw with depth,
  // and the views whose clears aren't retargeted because the guest goes on
  // drawing to them.
  RenderTargetKey depth_clear_retarget_last_;
  std::vector<RenderTargetKey> depth_clear_retarget_stay_;
  // The latest frame each render target was drawn in, and the one before it,
  // 0 for never.
  std::unordered_map<RenderTargetKey, std::pair<uint64_t, uint64_t>,
                     RenderTargetKey::Hasher>
      draw_target_last_frames_;
  // Render targets used by the draw call with the last successful update or
  // previous updates, unless a different or a totally new one was bound (or
  // surface info was changed), to avoid unneeded render target switching (which
  // is especially undesirable on tile-based GPUs) in the implementation if
  // simply disabling depth / stencil test or color writes and then re-enabling
  // (58410954 does this often with color). Must also be used to determine
  // whether it's safe to enable depth / stencil or writing to a specific color
  // render target in the pipeline for this draw call.
  // Only valid for non-pixel-shader-interlock paths.
  RenderTarget* last_update_accumulated_render_targets_
      [1 + xenos::kMaxColorRenderTargets] = {};
  // See last_update_height_used().
  uint32_t last_update_height_used_ = UINT32_MAX;
  // If false, the next update must copy last_update_used_render_targets_ to
  // last_update_accumulated_render_targets_ - it's not beneficial or even
  // incorrect to keep the previously bound render targets.
  bool are_accumulated_render_targets_valid_ = false;
  // After an update (for simplicity, even an unsuccessful update invalidates
  // this), contains needed ownership transfer sources for each of the current
  // render targets. They are reordered so for one source, all transfers are
  // consecutive in the array.
  std::vector<Transfer>
      last_update_transfers_[1 + xenos::kMaxColorRenderTargets];

  // Strip merge.
  // Appends a transfer into a strip-merged destination, band by band where its
  // sources aren't the same for all of them, the later bands from the carry.
  void AppendStripMergeTransfers(std::vector<Transfer>& transfers,
                                 const Transfer& transfer,
                                 RenderTargetKey carry);
  bool HasStripMergeCarries() const {
    return std::any_of(ownership_ranges_.cbegin(), ownership_ranges_.cend(),
                       [](const auto& range_pair) {
                         return !range_pair.second.strip_merge_carry.IsEmpty();
                       });
  }
  // Notes for the tiles of a render target of the draw that has been taken into
  // it where the plan of the draw makes them differ between the strips.
  void NoteStripMergePlacedDraw(const RenderTarget& render_target);
  // Whether a claim in the active session uses up the carry of the range.
  bool IsStripMergeCarryTaken(const OwnershipRange& range,
                              RenderTargetKey dest) const {
    return strip_merge_active_ && !range.strip_merge_carry.IsEmpty() &&
           (dest.strip_merged || !strip_merge_->draw_plan().keeps_carries);
  }
  // Updates the carry and the differences of a range that dest is about to own.
  void ClaimStripMergeTiles(OwnershipRange& range, RenderTargetKey dest,
                            bool is_overwritten);
  // A strip-own resolve of the merged first strip
  // (strip_merge_resolve_bottom_): one rectangle, rows past the first band
  // reading the strip-merged render target's later bands. False if the first
  // band's part of the resolve area isn't owned by one strip-merged render
  // target.
  bool GetStripMergedResolveRectangle(
      uint32_t base, uint32_t row_length, uint32_t rows, uint32_t pitch,
      std::vector<ResolveCopyDumpRectangle>& rectangles_out) const;
  // Calls function(start_tiles, range) for every ownership range overlapping
  // [extent_start, extent_end), which doesn't wrap, in order while it returns
  // true. False if it stopped the walk.
  template <typename Function>
  bool ForEachOwnershipRangeInExtent(uint32_t extent_start, uint32_t extent_end,
                                     Function function) const {
    auto it = ownership_ranges_.upper_bound(extent_start);
    if (it != ownership_ranges_.cbegin()) {
      --it;
    }
    for (; it != ownership_ranges_.cend() && it->first < extent_end; ++it) {
      if (it->second.end_tiles > extent_start &&
          !function(it->first, it->second)) {
        return false;
      }
    }
    return true;
  }
  StripMerge* strip_merge_ = nullptr;
  bool strip_merge_active_ = false;
  // Of the active session, the tile rows of the last band above the frame
  // bottom. The last strip has nothing below them.
  uint32_t strip_merge_last_band_tile_rows_ = 0;
  uint32_t strip_merge_resolve_bottom_ = 0;
  uint32_t strip_merge_resolve_clear_bottom_ = 0;
  // Whether the active session's strip-merged render target `key` can have the
  // tiles as every strip starts with them: it owns them, or they still have the
  // carry of its other render target.
  bool CanTakeStripMergeTiles(RenderTargetKey key, uint32_t start_tiles,
                              uint32_t end_tiles) const;
  // Gives the strip-merged render targets another band shape, destroying the
  // ones there are. False if there is a carry or the backend still uses one.
  bool SetStripMergeBands(uint32_t band_count, uint32_t band_tile_rows);
  // The strip-merged keys of the active session that use their other render
  // target: the carried ones, the other one than the carry's.
  std::vector<RenderTargetKey> strip_merge_alt_keys_;
  // The strip-merged key an active session draws to, strip_merge_alt set for
  // the carried keys.
  RenderTargetKey GetStripMergeSessionKey(RenderTargetKey key) const;
  // The rows from the top of a strip-merged render target with all it holds. In
  // a session those of the frame, as the later bands keep tiles that the first
  // strip alone took to another surface.
  uint32_t GetStripMergedOwnedRows(RenderTargetKey key) const;
  // Whether a strip-merged render target is one an ended session left in the
  // EDRAM ownership. An active session never draws to one.
  bool IsStripMergeEnded(RenderTargetKey key) const {
    return key.strip_merged &&
           !(strip_merge_active_ && GetStripMergeSessionKey(key) == key);
  }
  // Those owning tiles or holding depth, each once.
  std::vector<RenderTargetKey> GetStripMergeEnded() const;
  // Copies the band into the twin, which takes the key's place in the
  // ownership.
  void MaterializeStripMergeTwin(RenderTargetKey key);
  // Puts replacement wherever the key is an owner of an EDRAM range, without
  // merging the ranges.
  void ReplaceOwnershipKey(RenderTargetKey key, RenderTargetKey replacement);
  // Makes a range start at the tile.
  void SplitOwnershipRange(uint32_t tile);
  // Merges the adjacent ranges with the same owners.
  void MergeSameOwnershipRanges();
};

}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_RENDER_TARGET_CACHE_H_
