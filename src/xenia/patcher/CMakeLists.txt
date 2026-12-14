add_library(xenia-patcher STATIC)
xe_platform_sources(xenia-patcher ${CMAKE_CURRENT_SOURCE_DIR} RECURSIVE)
target_link_libraries(xenia-patcher PUBLIC xenia-base PRIVATE mbedtls)
xe_target_defaults(xenia-patcher)

xe_embed_compressed_bundle(xenia-patcher
    "${XENIA_DATA_REPOS_DIR}/game-patches/patches" patches)
# The assembler's table, and its words for every bundled block (for the
# tests), from the game-patches checkout's own tools.
execute_process(
    COMMAND ${Python3_EXECUTABLE} "${PROJECT_SOURCE_DIR}/tools/build/patch_asm_table.py"
        "${XENIA_DATA_REPOS_DIR}/game-patches" "${CMAKE_CURRENT_BINARY_DIR}"
    RESULT_VARIABLE _xe_asm_result)
if(NOT _xe_asm_result EQUAL 0)
  message(FATAL_ERROR "patch_asm_table.py failed")
endif()
target_include_directories(xenia-patcher PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${XENIA_DATA_REPOS_DIR}/game-patches/patch.py"
    "${PROJECT_SOURCE_DIR}/tools/build/patch_asm_table.py")

add_subdirectory(testing)
