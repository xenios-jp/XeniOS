set(_xe_ios_catalog "${PROJECT_SOURCE_DIR}/assets/apple/XeniOSAssets.xcassets")
set(_xe_ios_assets "${CMAKE_CURRENT_BINARY_DIR}/ios-assets")
file(GLOB_RECURSE _xe_ios_asset_inputs CONFIGURE_DEPENDS "${_xe_ios_catalog}/*")
set(_xe_ios_asset_devices --target-device iphone --target-device ipad)
set(_xe_ios_app_icon AppIcon)
set(_xe_ios_icon_inputs "")
set(_xe_ios_icon_copy "")
if(XE_IOS_CATALYST)
  set(_xe_ios_asset_devices --target-device mac --ui-framework-family uikit)
  # A Mac's icon is the Icon Composer one the macOS app uses (dark, drawn in the Mac's own icon
  # shape), not the iPhone's flat picture with its corners drawn in. actool names an icon after
  # its folder, and AppIcon is the catalogue's iPhone icon, so it is compiled as MacAppIcon.
  set(_xe_ios_icon_composer "${PROJECT_SOURCE_DIR}/assets/apple/AppIcon.icon")
  set(_xe_ios_mac_icon "${CMAKE_CURRENT_BINARY_DIR}/ios-icon/MacAppIcon.icon")
  file(GLOB_RECURSE _xe_ios_icon_inputs CONFIGURE_DEPENDS "${_xe_ios_icon_composer}/*")
  set(_xe_ios_icon_copy
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_xe_ios_mac_icon}"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${_xe_ios_icon_composer}" "${_xe_ios_mac_icon}")
  set(_xe_ios_app_icon MacAppIcon)
endif()
add_custom_command(
  OUTPUT "${_xe_ios_assets}/Assets.car" "${_xe_ios_assets}/asset-info.plist"
  # Afresh each time: merge_ios_assets.py copies every file here into the bundle.
  COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_xe_ios_assets}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${_xe_ios_assets}"
  ${_xe_ios_icon_copy}
  COMMAND xcrun actool "${_xe_ios_catalog}" ${_xe_ios_mac_icon}
    --compile "${_xe_ios_assets}" --platform ${XE_IOS_SDK}
    --minimum-deployment-target "${CMAKE_OSX_DEPLOYMENT_TARGET}"
    ${_xe_ios_asset_devices}
    --app-icon ${_xe_ios_app_icon} --include-all-app-icons
    --output-partial-info-plist "${_xe_ios_assets}/asset-info.plist"
    --output-format human-readable-text
  DEPENDS ${_xe_ios_asset_inputs} ${_xe_ios_icon_inputs}
  VERBATIM)
add_custom_target(xenia-app-ios-assets DEPENDS
  "${_xe_ios_assets}/Assets.car" "${_xe_ios_assets}/asset-info.plist")
add_dependencies(xenia-app xenia-app-ios-assets)
add_custom_command(TARGET xenia-app POST_BUILD
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/build/merge_ios_assets.py"
    "${_xe_ios_assets}" "$<TARGET_BUNDLE_DIR:xenia-app>"
  VERBATIM)
