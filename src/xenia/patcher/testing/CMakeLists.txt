xe_test_suite(xenia-patcher-tests ${CMAKE_CURRENT_SOURCE_DIR}
  LINKS
    capstone fmt imgui mbedtls
    xenia-apu xenia-base xenia-core xenia-cpu xenia-gpu
    xenia-hid-portal xenia-kernel xenia-ui xenia-patcher
)
# The game-patches repository the app carries, and the words its tools give
# every block of the bundled patch files.
if(TARGET xenia-patcher-tests)
  target_compile_definitions(xenia-patcher-tests PRIVATE
      XE_GAME_PATCHES_DIR="${XENIA_DATA_REPOS_DIR}/game-patches"
      XE_PATCH_ASM_WORDS="${CMAKE_CURRENT_BINARY_DIR}/../patch_asm_words.txt")
endif()
if(XE_TARGET_X86_64 AND TARGET xenia-patcher-tests)
  target_link_libraries(xenia-patcher-tests PRIVATE xenia-cpu-backend-x64)
elseif(XE_TARGET_AARCH64 AND TARGET xenia-patcher-tests)
  target_link_libraries(xenia-patcher-tests PRIVATE xenia-cpu-backend-a64)
endif()
# xenia-apu pulls in xenia-apu-sdl on Linux (see src/xenia/apu/CMakeLists.txt).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET xenia-patcher-tests)
  target_link_libraries(xenia-patcher-tests PRIVATE xenia-apu-sdl)
endif()
