/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/metal/metal_frame_shaders.h"

#import <Foundation/Foundation.h>
#import <QuartzCore/CABase.h>

#include <cstdint>
#include <iterator>
#include <mutex>

#include "xenia/base/logging.h"

namespace {
// Other translation units don't need them.
#include "xenia/ui/shaders/bytecode/metal/scene_generator_cs.h"
#include "xenia/ui/shaders/bytecode/metal/scene_upscaler_cs.h"
}  // namespace

namespace xe {
namespace ui {
namespace metal {

namespace {

// Kept until the app ends.
struct Made {
  std::mutex mutex;
  id<MTLDevice> device = nil;
  // By name.
  NSMutableDictionary<NSString*, id<MTLComputePipelineState>>* compute = nil;
  id<MTLLibrary> libraries[2] = {};

  void MakeCompute(id<MTLLibrary> library, NSString* name) {
    NSError* error = nil;
    id<MTLFunction> function = [library newFunctionWithName:name];
    id<MTLComputePipelineState> pipeline =
        function ? [device newComputePipelineStateWithFunction:function error:&error] : nil;
    if (pipeline) {
      compute[name] = pipeline;
    } else {
      XELOGE("Frame shaders: no pipeline for {}: {}", name.UTF8String,
             error ? error.localizedDescription.UTF8String : "unknown");
    }
    [pipeline release];
    [function release];
  }

  // With the mutex held.
  void Make(id<MTLDevice> with_device) {
    if (compute) {
      return;
    }
    @autoreleasepool {
      const double start = CACurrentMediaTime();
      device = [with_device retain];
      compute = [NSMutableDictionary new];
      const struct {
        const uint8_t* data;
        size_t size;
      } kLibraries[] = {
          {scene_generator_cs_metallib, sizeof(scene_generator_cs_metallib)},
          {scene_upscaler_cs_metallib, sizeof(scene_upscaler_cs_metallib)},
      };
      for (size_t i = 0; i < std::size(kLibraries); ++i) {
        dispatch_data_t data = dispatch_data_create(kLibraries[i].data, kLibraries[i].size, nullptr,
                                                    DISPATCH_DATA_DESTRUCTOR_DEFAULT);
        NSError* error = nil;
        libraries[i] = [device newLibraryWithData:data error:&error];
        dispatch_release(data);
        if (!libraries[i]) {
          XELOGE("Frame shaders: no library {}: {}", i,
                 error ? error.localizedDescription.UTF8String : "unknown");
          continue;
        }
        for (NSString* name in libraries[i].functionNames) {
          id<MTLFunction> function = [libraries[i] newFunctionWithName:name];
          const bool is_compute = function.functionType == MTLFunctionTypeKernel;
          [function release];
          if (is_compute) {
            MakeCompute(libraries[i], name);
          }
        }
      }
      XELOGI("Frame shaders: {} made in {:.0f} ms", compute.count,
             (CACurrentMediaTime() - start) * 1000.0);
    }
  }
};

Made& GetMade() {
  static Made* const made = new Made();
  return *made;
}

}  // namespace

void MetalFrameShaders::Prepare() {
  static std::once_flag once;
  std::call_once(once, [] {
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      id<MTLDevice> device = MTLCreateSystemDefaultDevice();
      if (device) {
        Made& made = GetMade();
        std::lock_guard<std::mutex> lock(made.mutex);
        made.Make(device);
      }
      [device release];
    });
  });
}

id<MTLComputePipelineState> MetalFrameShaders::Get(id<MTLDevice> device, NSString* name) {
  Made& made = GetMade();
  std::lock_guard<std::mutex> lock(made.mutex);
  made.Make(device);
  return made.compute[name];
}

}  // namespace metal
}  // namespace ui
}  // namespace xe
