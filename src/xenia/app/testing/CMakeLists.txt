xe_test_suite(xenia-app-tests ${CMAKE_CURRENT_SOURCE_DIR}
  LINKS xenia-base xenia-vfs
)
if(TARGET xenia-app-tests)
  target_sources(xenia-app-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../game_identity.cc)
endif()
