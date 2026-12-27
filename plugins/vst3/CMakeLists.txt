# Keep the SDK and all Objective-C++ targets out of core-only builds.
if(NOT APPLE)
    message(FATAL_ERROR "ConvTurn RT requires macOS.")
endif()
option(CT_EDITOR "Build the native AppKit editor and preview host" ON)
set(CT_SDK "${CMAKE_BINARY_DIR}/vst3sdk" CACHE PATH "Steinberg VST3 SDK checkout")
get_filename_component(sdk_root "${CT_SDK}" ABSOLUTE)
if(NOT EXISTS "${sdk_root}/public.sdk/source/vst/vstaudioeffect.h")
    message(FATAL_ERROR "Set CT_SDK to a complete VST3 SDK checkout. See docs/vst3.md.")
endif()
set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_IOS_TARGETS OFF CACHE BOOL "" FORCE)
set(SMTG_BUILD_UNIVERSAL_BINARY OFF CACHE BOOL "" FORCE)
set(SMTG_RUN_VST_VALIDATOR OFF CACHE BOOL "" FORCE)
set(SMTG_CREATE_MODULE_INFO OFF CACHE BOOL "" FORCE)
set(SMTG_CODE_SIGN_IDENTITY_MAC "-" CACHE STRING "" FORCE)

# The SDK probes xcodebuild even for Ninja. With standalone Command Line Tools,
# use their actual package version for this probe, in this CMake process only.
if(NOT XCODE AND NOT DEFINED ENV{XCODE_VERSION})
    execute_process(COMMAND xcode-select -p OUTPUT_VARIABLE toolchain OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(toolchain MATCHES "/CommandLineTools$")
        execute_process(COMMAND pkgutil --pkg-info=com.apple.pkg.CLTools_Executables
            OUTPUT_VARIABLE receipt COMMAND_ERROR_IS_FATAL ANY)
        string(REGEX MATCH "version: ([0-9]+[.][0-9]+)" match "${receipt}")
        set(XCODE_VERSION "${CMAKE_MATCH_1}")
        set(ENV{XCODE_VERSION} "${XCODE_VERSION}")
        set(ct_restore_clt_probe TRUE)
        message(STATUS "Using Command Line Tools ${XCODE_VERSION} (no Xcode IDE required)")
    endif()
endif()
add_subdirectory("${sdk_root}" sdk EXCLUDE_FROM_ALL)
if(ct_restore_clt_probe)
    unset(ENV{XCODE_VERSION})
endif()
smtg_enable_vst3_sdk()
smtg_add_vst3plugin(ConvTurnRT convturn_vst.cpp ids.hpp)
target_link_libraries(ConvTurnRT PRIVATE convturn sdk)
target_compile_definitions(ConvTurnRT PRIVATE CT_PLUGIN_VERSION="${PROJECT_VERSION}")
target_compile_options(ConvTurnRT PRIVATE -fno-fast-math -ffp-contract=off)
# Copy notices before signing the plug-in and the optional preview app.
function(ct_bundle_notices target)
    set(root "${CMAKE_CURRENT_SOURCE_DIR}/../..")
    set(resources "$<TARGET_BUNDLE_DIR:${target}>/Contents/Resources")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS
        "${sdk_root}/LICENSE.txt" "${root}/LICENSE" "${root}/LICENSING.md" "${root}/TRADEMARKS.md")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${resources}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${sdk_root}/LICENSE.txt" "${resources}/Steinberg-LICENSE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${root}/LICENSE" "${root}/LICENSING.md" "${root}/TRADEMARKS.md" "${resources}"
        VERBATIM)
endfunction()

ct_bundle_notices(ConvTurnRT)
if(CT_EDITOR)
    include(editor/targets.cmake)
endif()
configure_file(Info.plist.in Info.plist @ONLY)
# The bundle template must also be used on a no-op reconfigure. Replacing
# CMake's generated plist only after linking would invalidate the signature.
set_property(TARGET ConvTurnRT PROPERTY MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist")
set_property(TARGET ConvTurnRT APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/Info.plist")
# Sign the whole bundle after
# moduleinfotool has inspected its exported factory and written the manifest.
add_dependencies(ConvTurnRT moduleinfotool)
set(bundle "$<TARGET_BUNDLE_DIR:ConvTurnRT>")
add_custom_command(TARGET ConvTurnRT POST_BUILD
    COMMAND /usr/bin/codesign --force --sign - "${bundle}"
    COMMAND $<TARGET_FILE:moduleinfotool> -create -version ${PROJECT_VERSION}
            -path "${bundle}" -output "${bundle}/Contents/Resources/moduleinfo.json"
    COMMAND /usr/bin/codesign --force --sign - "${bundle}"
    VERBATIM)
# Opt-in test host. Nothing runs during a normal build.
add_executable(ct_vst_host EXCLUDE_FROM_ALL host.cpp
    "${sdk_root}/public.sdk/source/common/memorystream.cpp"
    "${sdk_root}/public.sdk/source/vst/hosting/module_mac.mm")
add_dependencies(ct_vst_host ConvTurnRT)
target_link_libraries(ct_vst_host PRIVATE convturn sdk_hosting "-framework Cocoa")
target_compile_options(ct_vst_host PRIVATE -fno-fast-math -ffp-contract=off "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
