xe_test_suite(xenia-gpu-tests ${CMAKE_CURRENT_SOURCE_DIR}
  LINKS
    xenia-apu xenia-apu-nop xenia-base xenia-core xenia-cpu
    xenia-gpu xenia-hid xenia-hid-nop xenia-hid-portal
    xenia-kernel xenia-patcher xenia-ui xenia-vfs
    capstone fmt glslang-spirv imgui libavcodec libavutil mspack snappy xxhash
)
if(TARGET xenia-gpu-tests)
  target_include_directories(xenia-gpu-tests PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/glslang)
  if(XE_TARGET_X86_64)
    target_link_libraries(xenia-gpu-tests PRIVATE xenia-cpu-backend-x64)
  elseif(XE_TARGET_AARCH64)
    target_link_libraries(xenia-gpu-tests PRIVATE xenia-cpu-backend-a64)
  endif()
endif()
