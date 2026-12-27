set(_xe_ios_entitlements "${PROJECT_SOURCE_DIR}/xenia_ios.entitlements")
# Info_ios.plist names the platform the bundle is for.
set(XE_IOS_PLIST_PLATFORM iPhoneOS)
set(XE_IOS_PLIST_DT_PLATFORM iphoneos)
set(XE_IOS_PLIST_MINIMUM_OS_KEY MinimumOSVersion)
set(XE_IOS_PLIST_DISC_IMAGE_RANK Default)
# iPhone and iPad.
set(XE_IOS_PLIST_DEVICE_FAMILIES "<integer>1</integer><integer>2</integer>")
# iPhone and iPad follow the system appearance.
set(XE_IOS_PLIST_INTERFACE_STYLE "")
if(XE_IOS_CATALYST)
  # A Mac's XeniOS is always dark: its windows, menus and AppKit panels.
  set(XE_IOS_PLIST_INTERFACE_STYLE "<key>UIUserInterfaceStyle</key>
  <string>Dark</string>")
  # A Mac process: JIT through MAP_JIT, as the macOS app has it.
  set(_xe_ios_entitlements "${PROJECT_SOURCE_DIR}/xenia_catalyst.entitlements")
  set(XE_IOS_PLIST_PLATFORM MacOSX)
  set(XE_IOS_PLIST_DT_PLATFORM macosx)
  # Catalyst and macOS share version numbers from 26 on.
  set(XE_IOS_PLIST_MINIMUM_OS_KEY LSMinimumSystemVersion)
  # On a Mac, .iso and other disk images belong to the system's own handlers; the app only
  # offers to open them.
  set(XE_IOS_PLIST_DISC_IMAGE_RANK Alternate)
  # "Optimize Interface for Mac": the Mac idiom, drawn at the Mac's own point size with Mac
  # controls and sheets, instead of the iPad layout scaled to 77%.
  set(XE_IOS_PLIST_DEVICE_FAMILIES "<integer>6</integer>")
endif()
set(XENIA_IOS_COMPATIBILITY_DATA_DIR
    "${XENIA_DATA_REPOS_DIR}/xenia-manager-database/data/game-compatibility"
    CACHE PATH "Existing native launcher compatibility data")
foreach(_xe_ios_data
    "${XENIA_DATA_REPOS_DIR}/SDL_GameControllerDB/gamecontrollerdb.txt"
    "${XENIA_DATA_REPOS_DIR}/game-patches/patches"
    "${XENIA_IOS_COMPATIBILITY_DATA_DIR}")
  if(NOT EXISTS "${_xe_ios_data}")
    message(FATAL_ERROR "Missing iOS bundled data: ${_xe_ios_data}")
  endif()
endforeach()
# Compile the asset catalog for both Xcode and command-line builds.
add_executable(xenia-app MACOSX_BUNDLE
  ${CMAKE_CURRENT_SOURCE_DIR}/xenia_main_ios.mm
  ${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/app/windowed_app_main_ios.mm
)
set_target_properties(xenia-app PROPERTIES
  OUTPUT_NAME "XeniOS"
  SKIP_BUILD_RPATH TRUE
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info_ios.plist"
  MACOSX_BUNDLE_BUNDLE_NAME "XeniOS"
  MACOSX_BUNDLE_GUI_IDENTIFIER "com.xenios"
  # Placeholders: tools/build_apple_release.sh stamps release builds.
  MACOSX_BUNDLE_BUNDLE_VERSION "1"
  MACOSX_BUNDLE_SHORT_VERSION_STRING "1.0"
  XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.xenios"
  XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
  XCODE_ATTRIBUTE_CODE_SIGN_ENTITLEMENTS
    "${_xe_ios_entitlements}")
target_sources(xenia-app PRIVATE "${_xe_ios_entitlements}")
# Edge's title databases, for the library's cover art (GetBoxArtUrls): x360db
# for the 360 and its indie games, xdb for the original Xbox.
target_sources(xenia-app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/game_title_db.cc)
# The library's game names and disc sets.
target_sources(xenia-app PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/game_identity.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/game_title.cc
)
# Whether an update being installed fits the library's copies.
target_sources(xenia-app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/title_update_check.cc)
# The patch checks of the library's copies, without running them.
target_sources(xenia-app PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/copy_patch_check.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/copy_patch_store.cc
)
# GPU Lab: Trace Bench's replay viewer for frames captured in games, and the
# per-pass metrics.
target_sources(xenia-app PRIVATE
  ${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/gpu_lab/gpu_lab_ios.mm
  ${PROJECT_SOURCE_DIR}/src/xenia/gpu/metal/metal_trace_dump.cc
  ${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/gpu_lab/metal_pass_formats.cc
  ${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/gpu_lab/metal_pass_metrics.cc
  ${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/gpu_lab/metal_trace_viewer.cc
  ${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/gpu_lab/trace_viewer_ios.mm
)
target_include_directories(xenia-app PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/glslang")
xe_embed_compressed_bundle(xenia-app
    "${XENIA_DATA_REPOS_DIR}/x360db/games.json"
    game_db)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/assets/xdb/games.json")
xe_embed_compressed_bundle(xenia-app
    "${PROJECT_SOURCE_DIR}/assets/xdb/games.json"
    xbox_db)
target_include_directories(xenia-app PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/rapidjson/include")
target_compile_definitions(xenia-app PRIVATE
  XBYAK_NO_OP_NAMES
  XBYAK_ENABLE_OMITTED_OPERAND
)
target_link_libraries(xenia-app PRIVATE
  xenia-apu
  xenia-apu-nop
  xenia-apu-phase
  xenia-apu-sdl
  xenia-apu-voice-apple
  xenia-base
  xenia-core
  xenia-cpu
  xenia-cpu-backend-a64
  xenia-gpu
  xenia-gpu-metal
  xenia-helper-sdl
  xenia-hid
  xenia-hid-keyboard
  xenia-hid-nop
  xenia-hid-sdl
  xenia-hid-touch
  xenia-kernel
  xenia-patcher
  xenia-ui
  xenia-ui-ios
  xenia-ui-metal
  xenia-vfs
  capstone
  dxbc
  fmt
  imgui
  libavcodec
  libavformat
  libavutil
  mspack
  snappy
  xxhash
  "-framework AVFoundation"
  "-framework AudioToolbox"
  "-framework CoreFoundation"
  "-framework Foundation"
  "-framework GameController"
  "-framework Metal"
  "-framework MetalKit"
  "-framework MetricKit"
  "-framework Network"
  "-framework QuartzCore"
  "-framework Security"
  "-framework UIKit"
  "-framework UniformTypeIdentifiers"
  "-framework UserNotifications"
)
target_link_options(xenia-app PRIVATE
  "-Wl,-u,___clear_cache"
  "-Wl,-rpath,@executable_path/Frameworks"
  "-Wl,-rpath,@loader_path/Frameworks"
)
target_include_directories(xenia-app PRIVATE
  "${PROJECT_SOURCE_DIR}/third_party/rapidjson/include"
)
xe_embed_binary_assets(xenia-app "${PROJECT_SOURCE_DIR}/assets/icons" icons)
xe_embed_compressed_bundle(xenia-app
  "${XENIA_IOS_COMPATIBILITY_DATA_DIR}"
  game_compat)
# Where NSBundle looks for resources: the bundle's top on iOS, Contents/Resources
# in a Mac bundle.
set(_xe_ios_resources "$<TARGET_BUNDLE_DIR:xenia-app>")
if(XE_IOS_CATALYST)
  set(_xe_ios_resources "$<TARGET_BUNDLE_CONTENT_DIR:xenia-app>/Resources")
endif()
# License notices shown in Settings > About > Acknowledgements, and Xenia's own license
# (BSD: binary redistribution has to carry the notice). The JSON is generated by
# tools/ios/gen_acknowledgements.py and checked in.
add_custom_command(TARGET xenia-app POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different
          "${PROJECT_SOURCE_DIR}/assets/apple/Acknowledgements.json"
          "${_xe_ios_resources}/Acknowledgements.json"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different
          "${PROJECT_SOURCE_DIR}/LICENSE"
          "${_xe_ios_resources}/LICENSE.txt"
  VERBATIM)
# The NSLocalizedString table: English only for now (keys are the English text), generated by
# tools/ios/gen_localizable_strings.py and checked in. plutil also rejects a malformed table.
add_custom_command(TARGET xenia-app POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${_xe_ios_resources}/Base.lproj"
  COMMAND plutil -convert binary1
          -o "${_xe_ios_resources}/Base.lproj/Localizable.strings"
          "${PROJECT_SOURCE_DIR}/assets/apple/Base.lproj/Localizable.strings"
  VERBATIM)
# The crash reporter extension (iOS 27): the system runs it after XeniOS
# crashes, and it reads xe_ios_crash_context from the crashed process. It goes in
# Extensions/, where iOS 26 ignores it; packaging signs it apart from the app.
# Off by default: SideStore gives the app a new identifier but only renames
# extensions in PlugIns/, so an app carrying this one fails to install there.
option(XENIA_IOS_CRASH_REPORTER "Embed the iOS 27 crash reporter extension" OFF)
if(XENIA_IOS_CRASH_REPORTER AND XE_IOS_SDK STREQUAL "iphoneos")
  execute_process(COMMAND xcrun --sdk iphoneos --show-sdk-path
    OUTPUT_VARIABLE _xe_ios_sdk OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
  set(_xe_crash_reporter_src "${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/crash_reporter")
  set(_xe_crash_reporter_header
      "${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/shared/ios_crash_context.h")
  set(_xe_crash_reporter_appex "${CMAKE_CURRENT_BINARY_DIR}/XeniOSCrashReporter.appex")
  add_custom_command(
    OUTPUT "${_xe_crash_reporter_appex}/XeniOSCrashReporter"
           "${_xe_crash_reporter_appex}/Info.plist"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_xe_crash_reporter_appex}"
    COMMAND xcrun --sdk iphoneos swiftc
            -target arm64-apple-ios27.0 -sdk "${_xe_ios_sdk}"
            -swift-version 5 -parse-as-library -O -application-extension
            -module-name XeniOSCrashReporter
            -import-objc-header "${_xe_crash_reporter_header}"
            "${_xe_crash_reporter_src}/crash_reporter_extension.swift"
            -Xlinker -application_extension
            # As Xcode links extensions: NSExtensionMain sets up the launch
            # before the Swift @main runs, and AppExtension.main traps without it.
            -Xlinker -e -Xlinker _NSExtensionMain
            -o "${_xe_crash_reporter_appex}/XeniOSCrashReporter"
    COMMAND plutil -convert binary1 -o "${_xe_crash_reporter_appex}/Info.plist"
            "${_xe_crash_reporter_src}/Info.plist"
    # Signed whole here so the app's own ad-hoc signature can seal it.
    COMMAND codesign --force --sign - "${_xe_crash_reporter_appex}"
    DEPENDS "${_xe_crash_reporter_src}/crash_reporter_extension.swift"
            "${_xe_crash_reporter_src}/Info.plist"
            "${_xe_crash_reporter_header}"
    COMMENT "Building XeniOSCrashReporter.appex"
    VERBATIM)
  add_custom_target(xenia-ios-crash-reporter
    DEPENDS "${_xe_crash_reporter_appex}/XeniOSCrashReporter"
            "${_xe_crash_reporter_appex}/Info.plist")
  add_dependencies(xenia-app xenia-ios-crash-reporter)
  # POST_BUILD runs only when the app links: relink it when the extension changes.
  set_property(TARGET xenia-app APPEND PROPERTY LINK_DEPENDS
               "${_xe_crash_reporter_appex}/XeniOSCrashReporter")
  add_custom_command(TARGET xenia-app POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${_xe_crash_reporter_appex}"
            "$<TARGET_BUNDLE_DIR:xenia-app>/Extensions/XeniOSCrashReporter.appex"
    VERBATIM)
endif()
# The JIT helper: the extension XeniOS starts to attach the device's debug
# server to itself, in place of StikDebug (ui/ios/launcher/ios_builtin_jit.mm).
# StikJIT's sources are compiled into it with the idevice library they wrap. It
# goes in PlugIns/, where installers that rename the app rename its extensions.
option(XENIA_IOS_BUILTIN_JIT "Embed the JIT helper extension (built-in JIT)" ON)
if(XENIA_IOS_BUILTIN_JIT AND XE_IOS_SDK STREQUAL "iphoneos")
  execute_process(COMMAND xcrun --sdk iphoneos --show-sdk-path
    OUTPUT_VARIABLE _xe_jit_helper_sdk OUTPUT_STRIP_TRAILING_WHITESPACE
    COMMAND_ERROR_IS_FATAL ANY)
  set(_xe_jit_helper_src "${PROJECT_SOURCE_DIR}/src/xenia/ui/ios/jit_helper")
  set(_xe_stikjit "${PROJECT_SOURCE_DIR}/third_party/StikJIT")
  if(NOT EXISTS "${_xe_stikjit}/idevice/libidevice_ffi.a")
    message(FATAL_ERROR "Missing third_party/StikJIT (git submodule update --init), "
                        "or configure with -DXENIA_IOS_BUILTIN_JIT=OFF")
  endif()
  file(GLOB _xe_stikjit_sources CONFIGURE_DEPENDS "${_xe_stikjit}/Sources/*.swift")
  set(_xe_jit_helper_appex "${CMAKE_CURRENT_BINARY_DIR}/XeniOSJITHelper.appex")
  add_custom_command(
    OUTPUT "${_xe_jit_helper_appex}/XeniOSJITHelper"
           "${_xe_jit_helper_appex}/Info.plist"
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_xe_jit_helper_appex}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_xe_jit_helper_appex}"
    COMMAND xcrun --sdk iphoneos swiftc
            -target arm64-apple-ios${CMAKE_OSX_DEPLOYMENT_TARGET} -sdk "${_xe_jit_helper_sdk}"
            -swift-version 5 -parse-as-library -O -application-extension
            -module-name XeniOSJITHelper
            # StikJIT's own imports of its C modules warn outside a framework build.
            -suppress-warnings
            -I "${_xe_stikjit}/idevice" -I "${_xe_stikjit}/iokit"
            "${_xe_jit_helper_src}/jit_helper_extension.swift"
            "${_xe_jit_helper_src}/jit_helper_pairing.swift"
            ${_xe_stikjit_sources}
            -L "${_xe_stikjit}/idevice" -Xlinker -hidden-lidevice_ffi
            -framework JavaScriptCore -framework Network -framework Security
            -framework CFNetwork -framework SystemConfiguration -framework IOKit
            -Xlinker -application_extension -Xlinker -dead_strip
            # The helper's own NSExtensionMain runs first (jit_helper_extension.swift).
            -Xlinker -e -Xlinker _NSExtensionMain
            -o "${_xe_jit_helper_appex}/XeniOSJITHelper"
    COMMAND plutil -convert binary1 -o "${_xe_jit_helper_appex}/Info.plist"
            "${_xe_jit_helper_src}/Info.plist"
    # StikJIT finds its scripts in the bundle of the code that asks for them.
    COMMAND "${CMAKE_COMMAND}" -E copy
            "${_xe_stikjit}/Scripts/universal.js" "${_xe_stikjit}/Scripts/legacy.js"
            "${_xe_jit_helper_appex}/"
    COMMAND "${CMAKE_COMMAND}" -E copy
            "${_xe_stikjit}/LICENSE" "${_xe_jit_helper_appex}/StikJIT-LICENSE.txt"
    # Signed whole here so the app's own ad-hoc signature can seal it.
    COMMAND codesign --force --sign -
            --entitlements "${_xe_jit_helper_src}/jit_helper.entitlements"
            "${_xe_jit_helper_appex}"
    DEPENDS "${_xe_jit_helper_src}/jit_helper_extension.swift"
            "${_xe_jit_helper_src}/jit_helper_pairing.swift"
            "${_xe_jit_helper_src}/Info.plist"
            "${_xe_jit_helper_src}/jit_helper.entitlements"
            ${_xe_stikjit_sources}
            "${_xe_stikjit}/idevice/libidevice_ffi.a"
            "${_xe_stikjit}/idevice/idevice.h"
            "${_xe_stikjit}/idevice/module.modulemap"
            "${_xe_stikjit}/iokit/StikJITIOKit.h"
            "${_xe_stikjit}/iokit/module.modulemap"
            "${_xe_stikjit}/LICENSE"
            "${_xe_stikjit}/Scripts/universal.js"
            "${_xe_stikjit}/Scripts/legacy.js"
    COMMENT "Building XeniOSJITHelper.appex"
    VERBATIM)
  add_custom_target(xenia-ios-jit-helper
    DEPENDS "${_xe_jit_helper_appex}/XeniOSJITHelper"
            "${_xe_jit_helper_appex}/Info.plist")
  add_dependencies(xenia-app xenia-ios-jit-helper)
  # POST_BUILD runs only when the app links: relink it when the helper changes.
  set_property(TARGET xenia-app APPEND PROPERTY LINK_DEPENDS
               "${_xe_jit_helper_appex}/XeniOSJITHelper")
  add_custom_command(TARGET xenia-app POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E rm -rf
            "$<TARGET_BUNDLE_DIR:xenia-app>/PlugIns/XeniOSJITHelper.appex"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${_xe_jit_helper_appex}"
            "$<TARGET_BUNDLE_DIR:xenia-app>/PlugIns/XeniOSJITHelper.appex"
    VERBATIM)
endif()
include(${PROJECT_SOURCE_DIR}/cmake/ios/Assets.cmake)
if(XE_IOS_CATALYST)
  # Signed ad hoc like the macOS app, last, after every step that fills the bundle.
  add_custom_command(TARGET xenia-app POST_BUILD
    COMMAND codesign --force --deep --sign - --entitlements "${_xe_ios_entitlements}"
            "$<TARGET_BUNDLE_DIR:xenia-app>"
    VERBATIM)
else()
  set(_xe_ios_package_command
    /bin/bash "${PROJECT_SOURCE_DIR}/tools/package_ios_ipa.sh"
    "$<TARGET_BUNDLE_DIR:xenia-app>"
    "${_xe_ios_entitlements}"
    "$<TARGET_BUNDLE_DIR:xenia-app>/../XeniOS.ipa"
    "$<TARGET_BUNDLE_DIR:xenia-app>/../XeniOS.requested-entitlements.plist"
    "$<TARGET_BUNDLE_DIR:xenia-app>/../XeniOS.signed-entitlements.plist")
  # CMake rewrites the bundle's Info.plist from the template whenever it regenerates,
  # dropping the icon keys the post-build step merged, so packaging merges them again.
  add_custom_target(xenia-app-ios-package
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/build/merge_ios_assets.py"
      "${_xe_ios_assets}" "$<TARGET_BUNDLE_DIR:xenia-app>"
    COMMAND ${_xe_ios_package_command}
    DEPENDS xenia-app
    VERBATIM)
endif()
xe_target_defaults(xenia-app)
