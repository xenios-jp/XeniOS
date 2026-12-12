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

#include "third_party/metal-cpp/Metal/Metal.hpp"
#include "xenia/gpu/metal/metal_encode_queue.h"

namespace xe {
namespace gpu {
namespace metal {

// The calls the guest's draws make on the open render encoder, named as on
// MTL::RenderCommandEncoder. Each is a packet: recorded for the encode thread
// with a queue, otherwise made on the encoder at once.
class MetalRenderEncoderProxy {
 public:
  using Op = MetalEncodeQueue::Op;
  using Packet = MetalEncodeQueue::Packet;
  // A null encoder detaches the proxy when the pass ends.
  void Attach(MTL::RenderCommandEncoder* encoder, MetalEncodeQueue* queue) {
    encoder_ = encoder;
    queue_ = encoder ? queue : nullptr;
    if (queue_) {
      queue_->SetEncoder(encoder);
    }
  }
  MetalEncodeQueue* queue() const { return queue_; }

  void setViewport(const MTL::Viewport& viewport) {
    Put(Op::kViewport, [&](Packet& p) { p.viewport = viewport; });
  }
  void setScissorRect(const MTL::ScissorRect& rect) {
    Put(Op::kScissor, [&](Packet& p) { p.scissor = rect; });
  }
  void setRenderPipelineState(MTL::RenderPipelineState* state) {
    Object(Op::kPipeline, state, 0, 0);
  }
  void setCullMode(MTL::CullMode mode) { Enum(Op::kCullMode, uint32_t(mode)); }
  void setFrontFacingWinding(MTL::Winding winding) {
    Enum(Op::kWinding, uint32_t(winding));
  }
  void setTriangleFillMode(MTL::TriangleFillMode mode) {
    Enum(Op::kFillMode, uint32_t(mode));
  }
  void setDepthClipMode(MTL::DepthClipMode mode) {
    Enum(Op::kDepthClipMode, uint32_t(mode));
  }
  void setDepthBias(float bias, float slope, float clamp) {
    Put(Op::kDepthBias, [&](Packet& p) {
      p.f[0] = bias;
      p.f[1] = slope;
      p.f[2] = clamp;
    });
  }
  void setDepthStencilState(MTL::DepthStencilState* state) {
    Object(Op::kDepthStencil, state, 0, 0);
  }
  void setStencilReferenceValues(uint32_t front, uint32_t back) {
    Put(Op::kStencilReferences, [&](Packet& p) {
      p.u32[0] = front;
      p.u32[1] = back;
    });
  }
  void setBlendColor(float r, float g, float b, float a) {
    Put(Op::kBlendColor, [&](Packet& p) {
      p.f[0] = r;
      p.f[1] = g;
      p.f[2] = b;
      p.f[3] = a;
    });
  }
  void setVertexBuffer(const MTL::Buffer* buffer, NS::UInteger offset,
                       NS::UInteger index) {
    Object(Op::kVertexBuffer, buffer, offset, index);
  }
  void setVertexBufferOffset(NS::UInteger offset, NS::UInteger index) {
    Object(Op::kVertexBufferOffset, nullptr, offset, index);
  }
  void setFragmentBuffer(const MTL::Buffer* buffer, NS::UInteger offset,
                         NS::UInteger index) {
    Object(Op::kFragmentBuffer, buffer, offset, index);
  }
  void setFragmentBufferOffset(NS::UInteger offset, NS::UInteger index) {
    Object(Op::kFragmentBufferOffset, nullptr, offset, index);
  }
  void setTessellationFactorBuffer(const MTL::Buffer* buffer,
                                   NS::UInteger offset, NS::UInteger stride) {
    Object(Op::kTessellationFactorBuffer, buffer, offset, stride);
  }
  void useResource(const MTL::Resource* resource, MTL::ResourceUsage usage) {
    Object(Op::kUseResource, resource, usage, 0);
  }
  void waitForFence(const MTL::Fence* fence, MTL::RenderStages stages) {
    Object(Op::kWaitForFence, fence, stages, 0);
  }
  void updateFence(const MTL::Fence* fence, MTL::RenderStages stages) {
    Object(Op::kUpdateFence, fence, stages, 0);
  }
  void memoryBarrier(MTL::BarrierScope scope, MTL::RenderStages after,
                     MTL::RenderStages before) {
    Object(Op::kMemoryBarrier, nullptr, scope, after, before);
  }
  void setVisibilityResultMode(MTL::VisibilityResultMode mode,
                               NS::UInteger offset) {
    Object(Op::kVisibilityResultMode, nullptr, mode, offset);
  }
  void drawPrimitives(MTL::PrimitiveType type, NS::UInteger start,
                      NS::UInteger count, NS::UInteger instances,
                      NS::UInteger base_instance) {
    Draw(Op::kDrawPrimitives, uint32_t(type), start, count, instances,
         base_instance);
  }
  void drawIndexedPrimitives(MTL::PrimitiveType type, NS::UInteger count,
                             MTL::IndexType index_type,
                             const MTL::Buffer* buffer, NS::UInteger offset,
                             NS::UInteger instances, NS::Integer base_vertex,
                             NS::UInteger base_instance) {
    Put(Op::kDrawIndexedPrimitives, [&](Packet& p) {
      p.u32[0] = uint32_t(type);
      p.u32[1] = uint32_t(index_type);
      p.o.object = const_cast<MTL::Buffer*>(buffer);
      p.o.a = count;
      p.o.b = offset;
      p.o.c = instances;
      p.o.d = (uint64_t(uint32_t(base_vertex)) << 32) | uint32_t(base_instance);
    });
  }
  void drawPatches(NS::UInteger control_points, NS::UInteger start,
                   NS::UInteger count, NS::UInteger instances,
                   NS::UInteger base_instance) {
    Draw(Op::kDrawPatches, uint32_t(control_points), start, count, instances,
         base_instance);
  }

 private:
  template <typename Fill>
  void Put(Op op, Fill&& fill) {
    Packet& p = queue_ ? queue_->Record(op) : direct_;
    p.op = op;
    fill(p);
    if (!queue_) {
      MetalEncodeQueue::Execute(encoder_, direct_);
    }
  }
  void Enum(Op op, uint32_t value) {
    Put(op, [&](Packet& p) { p.u32[0] = value; });
  }
  void Object(Op op, const void* object, uint64_t a, uint64_t b,
              uint64_t c = 0) {
    Put(op, [&](Packet& p) {
      p.o.object = const_cast<void*>(object);
      p.o.a = a;
      p.o.b = b;
      p.o.c = c;
    });
  }
  void Draw(Op op, uint32_t value, uint64_t a, uint64_t b, uint64_t c,
            uint64_t d) {
    Put(op, [&](Packet& p) {
      p.u32[0] = value;
      p.o = {nullptr, a, b, c, d};
    });
  }

  MTL::RenderCommandEncoder* encoder_ = nullptr;
  MetalEncodeQueue* queue_ = nullptr;
  Packet direct_ = {};
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_RENDER_ENCODER_PROXY_H_
