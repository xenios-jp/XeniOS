/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Xenia Developers. All rights reserved.                      *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_RENDER_ENCODER_PROXY_H_
#define XENIA_GPU_METAL_METAL_RENDER_ENCODER_PROXY_H_

#include <array>
#include <cstring>
#include <optional>

#include "third_party/metal-cpp/Metal/Metal.hpp"
#include "xenia/gpu/metal/metal_encode_queue.h"

namespace xe {
namespace gpu {
namespace metal {

// The calls the guest's draws make on the open render encoder, named as on
// MTL::RenderCommandEncoder and recorded for the encode thread. A state the
// encoder has already is not set again.
class MetalRenderEncoderProxy {
 public:
  // What the encoder was last given, empty where that isn't known. Whoever
  // changes it on the encoder itself empties it here.
  struct State {
    struct Buffer {
      const MTL::Buffer* buffer;
      NS::UInteger offset;
    };
    // The low indices, where MetalArgumentBinder puts its descriptor heaps and
    // argument buffer.
    using Buffers = std::array<std::optional<Buffer>, 4>;
    std::optional<MTL::Viewport> viewport;
    std::optional<MTL::ScissorRect> scissor;
    std::optional<MTL::RenderPipelineState*> pipeline;
    std::optional<MTL::CullMode> cull_mode;
    std::optional<MTL::Winding> winding;
    std::optional<MTL::TriangleFillMode> fill_mode;
    std::optional<MTL::DepthClipMode> depth_clip_mode;
    std::optional<std::array<float, 3>> depth_bias;
    std::optional<MTL::DepthStencilState*> depth_stencil;
    std::optional<std::array<uint32_t, 2>> stencil_references;
    std::optional<std::array<float, 4>> blend_color;
    Buffers vertex_buffers;
    Buffers fragment_buffers;
  };
  State& state() { return state_; }

  // At the beginning of a pass.
  void Attach(MTL::RenderCommandEncoder* encoder) {
    queue_.SetEncoder(encoder);
    // The defaults of a render pass.
    state_ = {};
    state_.cull_mode = MTL::CullModeNone;
    state_.winding = MTL::WindingClockwise;
    state_.fill_mode = MTL::TriangleFillModeFill;
    state_.depth_clip_mode = MTL::DepthClipModeClip;
    state_.depth_bias = std::array<float, 3>();
    state_.stencil_references = std::array<uint32_t, 2>();
    state_.blend_color = std::array<float, 4>();
  }
  MetalEncodeQueue& queue() { return queue_; }

  void setViewport(const MTL::Viewport& viewport) {
    if (Changes(state_.viewport, viewport)) {
      queue_.Record([=](auto* e) { e->setViewport(viewport); });
    }
  }
  void setScissorRect(const MTL::ScissorRect& rect) {
    if (Changes(state_.scissor, rect)) {
      queue_.Record([=](auto* e) { e->setScissorRect(rect); });
    }
  }
  void setRenderPipelineState(MTL::RenderPipelineState* state) {
    if (Changes(state_.pipeline, state)) {
      queue_.Record([=](auto* e) { e->setRenderPipelineState(state); });
    }
  }
  void setCullMode(MTL::CullMode mode) {
    if (Changes(state_.cull_mode, mode)) {
      queue_.Record([=](auto* e) { e->setCullMode(mode); });
    }
  }
  void setFrontFacingWinding(MTL::Winding winding) {
    if (Changes(state_.winding, winding)) {
      queue_.Record([=](auto* e) { e->setFrontFacingWinding(winding); });
    }
  }
  void setTriangleFillMode(MTL::TriangleFillMode mode) {
    if (Changes(state_.fill_mode, mode)) {
      queue_.Record([=](auto* e) { e->setTriangleFillMode(mode); });
    }
  }
  void setDepthClipMode(MTL::DepthClipMode mode) {
    if (Changes(state_.depth_clip_mode, mode)) {
      queue_.Record([=](auto* e) { e->setDepthClipMode(mode); });
    }
  }
  void setDepthBias(float bias, float slope, float clamp) {
    if (Changes(state_.depth_bias, std::array{bias, slope, clamp})) {
      queue_.Record([=](auto* e) { e->setDepthBias(bias, slope, clamp); });
    }
  }
  void setDepthStencilState(MTL::DepthStencilState* state) {
    if (Changes(state_.depth_stencil, state)) {
      queue_.Record([=](auto* e) { e->setDepthStencilState(state); });
    }
  }
  void setStencilReferenceValues(uint32_t front, uint32_t back) {
    if (Changes(state_.stencil_references, std::array{front, back})) {
      queue_.Record(
          [=](auto* e) { e->setStencilReferenceValues(front, back); });
    }
  }
  void setBlendColor(float r, float g, float b, float a) {
    if (Changes(state_.blend_color, std::array{r, g, b, a})) {
      queue_.Record([=](auto* e) { e->setBlendColor(r, g, b, a); });
    }
  }
  void setVertexBuffer(const MTL::Buffer* buffer, NS::UInteger offset,
                       NS::UInteger index) {
    switch (BufferChange(state_.vertex_buffers, buffer, offset, index)) {
      case Change::kNone:
        break;
      case Change::kOffset:
        queue_.Record(
            [=](auto* e) { e->setVertexBufferOffset(offset, index); });
        break;
      case Change::kBuffer:
        queue_.Record(
            [=](auto* e) { e->setVertexBuffer(buffer, offset, index); });
        break;
    }
  }
  void setFragmentBuffer(const MTL::Buffer* buffer, NS::UInteger offset,
                         NS::UInteger index) {
    switch (BufferChange(state_.fragment_buffers, buffer, offset, index)) {
      case Change::kNone:
        break;
      case Change::kOffset:
        queue_.Record(
            [=](auto* e) { e->setFragmentBufferOffset(offset, index); });
        break;
      case Change::kBuffer:
        queue_.Record(
            [=](auto* e) { e->setFragmentBuffer(buffer, offset, index); });
        break;
    }
  }
  void setTessellationFactorBuffer(const MTL::Buffer* buffer,
                                   NS::UInteger offset, NS::UInteger stride) {
    queue_.Record([=](auto* e) {
      e->setTessellationFactorBuffer(buffer, offset, stride);
    });
  }
  void useResource(const MTL::Resource* resource, MTL::ResourceUsage usage,
                   MTL::RenderStages stages) {
    queue_.Record([=](auto* e) { e->useResource(resource, usage, stages); });
  }
  void waitForFence(const MTL::Fence* fence, MTL::RenderStages stages) {
    queue_.Record([=](auto* e) { e->waitForFence(fence, stages); });
  }
  void updateFence(const MTL::Fence* fence, MTL::RenderStages stages) {
    queue_.Record([=](auto* e) { e->updateFence(fence, stages); });
  }
  void memoryBarrier(MTL::BarrierScope scope, MTL::RenderStages after,
                     MTL::RenderStages before) {
    queue_.Record([=](auto* e) { e->memoryBarrier(scope, after, before); });
  }
  void setVisibilityResultMode(MTL::VisibilityResultMode mode,
                               NS::UInteger offset) {
    queue_.Record([=](auto* e) { e->setVisibilityResultMode(mode, offset); });
  }
  void drawPrimitives(MTL::PrimitiveType type, NS::UInteger start,
                      NS::UInteger count, NS::UInteger instances,
                      NS::UInteger base_instance) {
    queue_.Record([=](auto* e) {
      e->drawPrimitives(type, start, count, instances, base_instance);
    });
  }
  void drawIndexedPrimitives(MTL::PrimitiveType type, NS::UInteger count,
                             MTL::IndexType index_type,
                             const MTL::Buffer* buffer, NS::UInteger offset,
                             NS::UInteger instances, NS::Integer base_vertex,
                             NS::UInteger base_instance) {
    // Narrowed to fit into a packet.
    queue_.Record([=, type = uint8_t(type), index_type = uint8_t(index_type),
                   base_vertex = int32_t(base_vertex),
                   base_instance = uint32_t(base_instance)](auto* e) {
      e->drawIndexedPrimitives(MTL::PrimitiveType(type), count,
                               MTL::IndexType(index_type), buffer, offset,
                               instances, NS::Integer(base_vertex),
                               NS::UInteger(base_instance));
    });
  }
  void drawPatches(NS::UInteger control_points, NS::UInteger start,
                   NS::UInteger count, NS::UInteger instances,
                   NS::UInteger base_instance) {
    queue_.Record([=](auto* e) {
      e->drawPatches(control_points, start, count, nullptr, 0, instances,
                     base_instance);
    });
  }

 private:
  enum class Change { kNone, kOffset, kBuffer };

  template <typename T>
  static bool Changes(std::optional<T>& last, const T& value) {
    if (last && !std::memcmp(&*last, &value, sizeof(T))) {
      return false;
    }
    last = value;
    return true;
  }
  static Change BufferChange(State::Buffers& last_buffers,
                             const MTL::Buffer* buffer, NS::UInteger offset,
                             NS::UInteger index) {
    if (index >= last_buffers.size()) {
      return Change::kBuffer;
    }
    std::optional<State::Buffer>& last = last_buffers[index];
    const bool same_buffer = last && last->buffer == buffer;
    return !Changes(last, {buffer, offset}) ? Change::kNone
           : same_buffer                    ? Change::kOffset
                                            : Change::kBuffer;
  }

  MetalEncodeQueue queue_;
  State state_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_RENDER_ENCODER_PROXY_H_
