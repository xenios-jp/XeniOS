add_library(xenia-cpu STATIC)
xe_platform_sources(xenia-cpu ${CMAKE_CURRENT_SOURCE_DIR})
xe_platform_sources(xenia-cpu ${CMAKE_CURRENT_SOURCE_DIR}/backend)
xe_platform_sources(xenia-cpu ${CMAKE_CURRENT_SOURCE_DIR}/compiler)
xe_platform_sources(xenia-cpu ${CMAKE_CURRENT_SOURCE_DIR}/compiler/passes)
xe_platform_sources(xenia-cpu ${CMAKE_CURRENT_SOURCE_DIR}/hir)
xe_platform_sources(xenia-cpu ${CMAKE_CURRENT_SOURCE_DIR}/ppc)
target_include_directories(xenia-cpu PRIVATE
  ${PROJECT_SOURCE_DIR}/third_party/llvm/include
)
target_link_libraries(xenia-cpu PUBLIC mbedtls xenia-base mspack)
xe_target_defaults(xenia-cpu)

# The interpreter's pieces are 42,240 small template instances: 37 MB of debug
# information a file for 0.2 MB of code, about 4 GB in every build folder.
if(NOT MSVC)
  file(GLOB _piece_sources CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/backend/interpreter_pieces_*.cc)
  set_source_files_properties(${_piece_sources} PROPERTIES COMPILE_OPTIONS -g0)
endif()

if(XENIA_BUILD_MISC)
  add_subdirectory(replay)
endif()

if(XENIA_BUILD_TESTS)
  add_subdirectory(testing)
  add_subdirectory(ppc/testing)
endif()
