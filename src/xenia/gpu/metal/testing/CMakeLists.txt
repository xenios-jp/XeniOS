xe_test_suite(xenia-gpu-metal-tests ${CMAKE_CURRENT_SOURCE_DIR}
  LINKS
    xenia-apu xenia-apu-nop xenia-base xenia-core xenia-cpu
    xenia-gpu xenia-gpu-metal xenia-hid xenia-hid-nop xenia-hid-portal
    xenia-kernel xenia-patcher xenia-ui xenia-ui-metal xenia-vfs
    capstone fmt glslang-spirv imgui libavcodec libavutil mspack snappy xxhash
)
if(TARGET xenia-gpu-metal-tests)
  target_include_directories(xenia-gpu-metal-tests PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/glslang
    ${PROJECT_BINARY_DIR}/generated)
endif()
if(XE_TARGET_X86_64 AND TARGET xenia-gpu-metal-tests)
  target_link_libraries(xenia-gpu-metal-tests PRIVATE xenia-cpu-backend-x64)
elseif(XE_TARGET_AARCH64 AND TARGET xenia-gpu-metal-tests)
  target_link_libraries(xenia-gpu-metal-tests PRIVATE xenia-cpu-backend-a64)
endif()
