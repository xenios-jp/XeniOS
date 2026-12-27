add_library(xenia-gpu-metal STATIC
  metal_argument_binder.cc
  metal_argument_binder.h
  deferred_resolve.h
  draw_coverage.cc
  draw_coverage.h
  edram_model.cc
  edram_model.h
  metal_buffer_hazards.cc
  metal_buffer_hazards.h
  metal_command_processor.cc
  metal_command_processor.h
  metal_encode_queue.cc
  metal_encode_queue.h
  metal_frame_effects.cc
  metal_frame_effects.h
  metal_graphics_system.cc
  metal_graphics_system.h
  metal_heap_pool.cc
  metal_heap_pool.h
  metal_pass_observer.h
  metal_pipeline_archive.cc
  metal_pipeline_archive.h
  metal_pipeline_cache.cc
  metal_pipeline_cache.h
  metal_primitive_processor.cc
  metal_primitive_processor.h
  metal_render_encoder_proxy.h
  metal_render_passes.cc
  metal_render_target_cache.cc
  metal_render_target_resolve.cc
  metal_render_target_cache.h
  metal_resolve_encoder.cc
  metal_resolve_encoder.h
  metal_scene_upscale.cc
  metal_scene_upscale.h
  metal_shader.cc
  metal_shader.h
  metal_shader_library_cache.cc
  metal_shader_library_cache.h
  metal_shared_memory.cc
  metal_shared_memory.h
  metal_texture_cache.cc
  metal_texture_cache.h
  metal_transfer_encoder.cc
  metal_transfer_encoder.h
  metal_util.h
  metal_zpd_visibility_pool.cc
  metal_zpd_visibility_pool.h
)
target_include_directories(xenia-gpu-metal PRIVATE
  ${PROJECT_SOURCE_DIR}/third_party/glslang
)
# The stored Metal libraries' key, from the sources that shape them rather than
# the executable, so app updates that don't touch translation keep them.
# Runs every build; the header changes only when the key does.
set(XE_METAL_SHADER_CACHE_VERSION_H
    ${CMAKE_CURRENT_BINARY_DIR}/generated/xenia/gpu/metal/shader_cache_version.h)
add_custom_target(xenia-gpu-metal-shader-cache-version
  COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
          -DOUTPUT=${XE_METAL_SHADER_CACHE_VERSION_H}
          -P ${CMAKE_CURRENT_SOURCE_DIR}/shader_cache_version.cmake
  BYPRODUCTS ${XE_METAL_SHADER_CACHE_VERSION_H}
  VERBATIM
)
add_dependencies(xenia-gpu-metal xenia-gpu-metal-shader-cache-version)
target_include_directories(xenia-gpu-metal PRIVATE
  ${CMAKE_CURRENT_BINARY_DIR}/generated
)
target_link_libraries(xenia-gpu-metal PUBLIC
  xenia-base
  xenia-gpu
  xenia-ui-metal
  "-framework Foundation"
  "-framework Metal"
  "-framework MetalKit"
)
target_link_libraries(xenia-gpu-metal PRIVATE glslang-spirv)
# Use the pinned compiler dependency with Xenia's SPIR-V headers.
set(SPIRV2AIR_SPIRV_HEADERS_DIR
    ${PROJECT_SOURCE_DIR}/third_party/SPIRV-Headers/include)
include(${PROJECT_SOURCE_DIR}/third_party/spirv2air/cmake/spirv2air.cmake)
target_link_libraries(xenia-gpu-metal PRIVATE spirv2air::spirv2air)
xe_shader_rules_metal(xenia-gpu-metal ${CMAKE_CURRENT_SOURCE_DIR}/../shaders)
xe_shader_rules_slang(xenia-gpu-metal ${CMAKE_CURRENT_SOURCE_DIR}/../shaders
                      TARGET msl)
xe_target_defaults(xenia-gpu-metal)

if(XENIA_BUILD_TESTS)
  add_subdirectory(testing)
endif()

if(XENIA_BUILD_MISC)
  # Metal trace dump
  add_executable(xenia-gpu-metal-trace-dump
    ${CMAKE_CURRENT_SOURCE_DIR}/metal_trace_dump.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/metal_trace_dump_main.cc
    ${PROJECT_SOURCE_DIR}/src/xenia/base/console_app_main_posix.cc
  )
  target_include_directories(xenia-gpu-metal-trace-dump PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/glslang
  )
  target_link_libraries(xenia-gpu-metal-trace-dump PRIVATE
    xenia-apu xenia-apu-nop xenia-base xenia-core xenia-cpu
    xenia-gpu xenia-gpu-metal xenia-hid xenia-hid-nop xenia-hid-portal
    xenia-kernel xenia-patcher xenia-ui xenia-ui-metal xenia-vfs
    capstone fmt glslang-spirv imgui libavcodec libavutil mspack snappy xxhash
  )
  if(XE_TARGET_X86_64)
    target_link_libraries(xenia-gpu-metal-trace-dump PRIVATE xenia-cpu-backend-x64)
  endif()
  if(XE_TARGET_AARCH64)
    target_link_libraries(xenia-gpu-metal-trace-dump PRIVATE xenia-cpu-backend-a64)
  endif()
  xe_target_defaults(xenia-gpu-metal-trace-dump)
endif()

if(XE_PLATFORM_IOS AND XENIA_BUILD_IOS_TRACE_APP)
  # Xenia Trace Bench: the Metal trace dumper as an iPhone app, to replay .xtr
  # traces and capture .gputrace documents on the device.
  add_executable(xenia-gpu-metal-trace-app MACOSX_BUNDLE
    ${CMAKE_CURRENT_SOURCE_DIR}/metal_trace_dump.cc
    ${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/gpu_lab/metal_pass_formats.cc
    ${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/gpu_lab/metal_trace_viewer.cc
    ${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/gpu_lab/trace_bench_ios.mm
    ${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/gpu_lab/trace_viewer_ios.mm
  )
  target_include_directories(xenia-gpu-metal-trace-app PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/glslang
  )
  target_link_libraries(xenia-gpu-metal-trace-app PRIVATE
    xenia-apu xenia-apu-nop xenia-base xenia-core xenia-cpu
    xenia-cpu-backend-a64 xenia-gpu xenia-gpu-metal xenia-hid xenia-hid-nop
    xenia-kernel xenia-patcher xenia-ui xenia-ui-ios xenia-ui-metal xenia-vfs
    capstone dxbc fmt glslang-spirv imgui libavcodec libavformat libavutil
    mspack snappy xxhash
    "-framework AVFoundation" "-framework AudioToolbox"
    "-framework CoreGraphics" "-framework Foundation" "-framework GameController"
    "-framework Metal" "-framework MetalKit" "-framework QuartzCore"
    "-framework UIKit"
  )
  target_link_options(xenia-gpu-metal-trace-app PRIVATE
    "-Wl,-u,___clear_cache"
    "-Wl,-rpath,@executable_path/Frameworks"
    "-Wl,-rpath,@loader_path/Frameworks"
  )
  set_target_properties(xenia-gpu-metal-trace-app PROPERTIES
    OUTPUT_NAME "XeniaTraceBench"
    SKIP_BUILD_RPATH TRUE
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info_trace_ios.plist"
    MACOSX_BUNDLE_BUNDLE_NAME "Xenia Trace Bench"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.xenios.tracebench"
    MACOSX_BUNDLE_BUNDLE_VERSION "1"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "1.0"
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.xenios.tracebench"
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
  )
  xe_target_defaults(xenia-gpu-metal-trace-app)
endif()
