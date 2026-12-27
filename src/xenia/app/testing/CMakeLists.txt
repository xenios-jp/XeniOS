xe_test_suite(xenia-app-tests ${CMAKE_CURRENT_SOURCE_DIR}
  LINKS
    capstone fmt imgui mbedtls
    xenia-apu xenia-base xenia-core xenia-cpu xenia-gpu
    xenia-hid-portal xenia-kernel xenia-ui xenia-patcher xenia-vfs
)
if(TARGET xenia-app-tests)
  target_sources(xenia-app-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../game_identity.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../copy_patch_check.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../copy_patch_store.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/../title_update_check.cc)
  target_include_directories(xenia-app-tests PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/rapidjson/include)
  if(XE_TARGET_X86_64)
    target_link_libraries(xenia-app-tests PRIVATE xenia-cpu-backend-x64)
  elseif(XE_TARGET_AARCH64)
    target_link_libraries(xenia-app-tests PRIVATE xenia-cpu-backend-a64)
  endif()
  # xenia-apu pulls in xenia-apu-sdl on Linux (see src/xenia/apu/CMakeLists.txt).
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(xenia-app-tests PRIVATE xenia-apu-sdl)
  endif()
endif()
