xe_test_suite(xenia-gpu-tests ${CMAKE_CURRENT_SOURCE_DIR}
  LINKS fmt xenia-base xenia-core xenia-cpu xenia-gpu
)
if(TARGET xenia-gpu-tests)
  target_include_directories(xenia-gpu-tests PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/glslang)
endif()
